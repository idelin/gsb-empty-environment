package changebuffer

import (
	"errors"
	"fmt"
	"math/rand"
	"sync"
	"testing"
	"time"
)

// TestEngineLazyMergeBeforeExposure verifies the core invariant: cold-page
// increments stay in the buffer (disk image stale), and a point read triggers
// blocking ordered fusion + truncation before the record is visible.
func TestEngineLazyMergeBeforeExposure(t *testing.T) {
	eng := newTestEngine(t, EngineConfig{
		SpaceID: 1, PageSize: 1024, PoolCapacity: 4, HighWater: 1 << 30, LowWater: 1,
	})
	ref := NewReference(IndexSpec{SpaceID: 1}, 1024)

	base := []mutation{
		{typ: OpInsert, rid: RID{Key: 1, PK: 1}, payload: []byte("a")},
		{typ: OpInsert, rid: RID{Key: 2, PK: 1}, payload: []byte("bb")},
	}
	for _, m := range base {
		if err := applyMutationEngine(eng, m); err != nil {
			t.Fatal(err)
		}
		if err := applyMutationReference(ref, m); err != nil {
			t.Fatal(err)
		}
	}
	if n := eng.EvictAllLeaves(); n != 1 {
		t.Fatalf("evicted %d leaves, want 1", n)
	}
	rootID := eng.tree.root
	if diskPage, ok := eng.tree.disk.Read(rootID); !ok {
		t.Fatal("root page missing from disk")
	} else if _, ok := diskPage.Find(RID{Key: 1, PK: 1}); !ok {
		t.Fatal("base record missing from disk image")
	}

	cold := []mutation{
		{typ: OpInsert, rid: RID{Key: 3, PK: 1}, payload: []byte("ccc")},
		{typ: OpDeleteMark, rid: RID{Key: 1, PK: 1}},
		{typ: OpInsert, rid: RID{Key: 4, PK: 1}, payload: []byte("d")},
	}
	for _, m := range cold {
		if err := applyMutationEngine(eng, m); err != nil {
			t.Fatal(err)
		}
		if err := applyMutationReference(ref, m); err != nil {
			t.Fatal(err)
		}
	}
	if got := eng.BufferLen(); got != 3 {
		t.Fatalf("cold ops buffered=%d want 3", got)
	}
	// The disk image must still be stale: unmerged key 3 must not be there.
	if diskPage, _ := eng.tree.disk.Read(rootID); diskPage != nil {
		if _, ok := diskPage.Find(RID{Key: 3, PK: 1}); ok {
			t.Fatal("disk image must not expose unmerged buffered insert")
		}
	}

	// A point read forces the blocking merge of the whole page batch.
	rec, ok, err := eng.Get(RID{Key: 3, PK: 1})
	if err != nil || !ok || string(rec.Payload) != "ccc" || rec.State != RecAlive {
		t.Fatalf("Get key3 after merge: rec=%+v ok=%v err=%v", rec, ok, err)
	}
	if got := eng.BufferLen(); got != 0 {
		t.Fatalf("Get must truncate page batch, buffer=%d", got)
	}
	rec, ok, _ = eng.Get(RID{Key: 1, PK: 1})
	if !ok || rec.State != RecDeleted {
		t.Fatalf("delete-mark must be fused in SeqNo order: rec=%+v ok=%v", rec, ok)
	}
	compareSnapshots(t, eng, ref, "lazy-merge")

	// Scan without any explicit MergeAll also sees fused state.
	var seen []int64
	if err := eng.Scan(RID{Key: 0, PK: 0}, RID{Key: 100, PK: 100}, func(r Record) bool {
		seen = append(seen, r.RID.Key)
		return true
	}); err != nil {
		t.Fatal(err)
	}
	if fmt.Sprint(seen) != "[1 2 3 4]" {
		t.Fatalf("scan keys=%v want [1 2 3 4] (mark keeps key1 visible as deleted)", seen)
	}
}

// TestCleanOnceLowWaterMultiPage builds many leaf pages, buffers one mark per
// spread key, and verifies the background scan stops at the low water mark
// and the final state matches the reference.
func TestCleanOnceLowWaterMultiPage(t *testing.T) {
	const pageSize = 128 // capacity 64 -> roughly two 25-byte records per leaf
	eng := newTestEngine(t, EngineConfig{
		SpaceID: 5, PageSize: pageSize, PoolCapacity: 64,
		HighWater: 6, LowWater: 2,
	})
	ref := NewReference(IndexSpec{SpaceID: 5}, pageSize)

	for i := 0; i < 400; i++ {
		m := mutation{typ: OpInsert, rid: RID{Key: int64(i), PK: 1}, payload: []byte{byte(i & 0x7)}}
		if err := applyMutationEngine(eng, m); err != nil {
			t.Fatal(err)
		}
		if err := applyMutationReference(ref, m); err != nil {
			t.Fatal(err)
		}
	}
	eng.EvictAllLeaves()

	for i := 0; i < 120; i++ {
		m := mutation{typ: OpDeleteMark, rid: RID{Key: int64(i * 3), PK: 1}}
		if err := applyMutationEngine(eng, m); err != nil {
			t.Fatal(err)
		}
		if err := applyMutationReference(ref, m); err != nil {
			t.Fatal(err)
		}
	}
	if eng.BufferLen() != 120 {
		t.Fatalf("buffer len=%d want 120", eng.BufferLen())
	}
	report, err := eng.CleanOnce()
	if err != nil {
		t.Fatal(err)
	}
	if !report.Triggered || report.PagesMerged == 0 || report.OpsMerged == 0 {
		t.Fatalf("CleanOnce report=%+v", report)
	}
	if remaining := eng.BufferLen(); remaining > 2 {
		t.Fatalf("low water mark not honored: remaining=%d", remaining)
	}
	if _, err := eng.MergeAll(); err != nil {
		t.Fatal(err)
	}
	compareSnapshots(t, eng, ref, "clean-once-multi-page")
	if st := eng.Stats(); st.CleanRuns != 1 {
		t.Fatalf("CleanRuns=%d want 1", st.CleanRuns)
	}
}

// TestBackgroundCleanerDrains runs the periodic cleaner concurrently with a
// mixed stream and requires the buffer to drain and results to match.
func TestBackgroundCleanerDrains(t *testing.T) {
	eng := newTestEngine(t, EngineConfig{
		SpaceID: 6, PageSize: 512, PoolCapacity: 2,
		HighWater: 1, LowWater: 0,
	})
	ref := NewReference(IndexSpec{SpaceID: 6}, 512)
	eng.EvictAllLeaves()

	rng := rand.New(rand.NewSource(99))
	var stream []mutation
	for i := 0; i < 60; i++ {
		m := randomMutation(rng, 20, 3, 12)
		stream = append(stream, m)
		if err := applyMutationReference(ref, m); err != nil {
			t.Fatal(err)
		}
	}
	bg := eng.StartBackground(2 * time.Millisecond)
	defer bg.Stop()

	for _, m := range stream {
		if err := applyMutationEngine(eng, m); err != nil {
			t.Fatal(err)
		}
	}
	deadline := time.Now().Add(5 * time.Second)
	for time.Now().Before(deadline) && eng.BufferLen() > 0 {
		time.Sleep(5 * time.Millisecond)
	}
	bg.Stop()
	if got := eng.BufferLen(); got != 0 {
		t.Fatalf("background cleaner did not drain buffer: %d", got)
	}
	if _, err := eng.MergeAll(); err != nil {
		t.Fatal(err)
	}
	compareSnapshots(t, eng, ref, "background-drain")
}

// TestConcurrentWritesWithBackground hammers the engine from many goroutines
// while the background cleaner merges; run under -race. Each goroutine owns a
// disjoint key range with a deterministic mark/purge lifecycle.
func TestConcurrentWritesWithBackground(t *testing.T) {
	eng := newTestEngine(t, EngineConfig{
		SpaceID: 8, PageSize: 1024, PoolCapacity: 4,
		HighWater: 8, LowWater: 2,
	})
	bg := eng.StartBackground(time.Millisecond)
	defer bg.Stop()

	const goroutines = 8
	const perG = 120
	var wg sync.WaitGroup
	errCh := make(chan error, goroutines)
	for g := 0; g < goroutines; g++ {
		wg.Add(1)
		go func(g int) {
			defer wg.Done()
			base := int64(g * perG)
			for i := 0; i < perG; i++ {
				rid := RID{Key: base + int64(i), PK: 1}
				if err := eng.Insert(rid, []byte("v")); err != nil {
					errCh <- err
					return
				}
			}
			for i := 0; i < perG; i++ {
				if i%2 == 0 {
					rid := RID{Key: base + int64(i), PK: 1}
					if err := eng.DeleteMark(rid); err != nil {
						errCh <- err
						return
					}
				}
			}
			for i := 0; i < perG; i++ {
				if i%4 == 0 {
					rid := RID{Key: base + int64(i), PK: 1}
					if err := eng.DeletePurge(rid); err != nil {
						errCh <- err
						return
					}
				}
			}
		}(g)
	}
	wg.Wait()
	close(errCh)
	for err := range errCh {
		if err != nil {
			t.Fatalf("concurrent op: %v", err)
		}
	}
	bg.Stop()
	if _, err := eng.MergeAll(); err != nil {
		t.Fatal(err)
	}
	recs, err := eng.ScanAll()
	if err != nil {
		t.Fatal(err)
	}
	got := snapshotMap(recs)
	for g := 0; g < goroutines; g++ {
		base := int64(g * perG)
		for i := 0; i < perG; i++ {
			rid := RID{Key: base + int64(i), PK: 1}
			rec, present := got[rid]
			switch {
			case i%4 == 0:
				if present {
					t.Fatalf("key %d should be purged, got %+v", rid.Key, rec)
				}
			case i%2 == 0:
				if !present || rec.State != RecDeleted {
					t.Fatalf("key %d should be delete-marked, present=%v rec=%+v", rid.Key, present, rec)
				}
			default:
				if !present || rec.State != RecAlive || string(rec.Payload) != "v" {
					t.Fatalf("key %d should be alive with payload, present=%v rec=%+v", rid.Key, present, rec)
				}
			}
		}
	}
}

func TestEngineCloseRejectsOps(t *testing.T) {
	eng, err := NewEngine(EngineConfig{SpaceID: 1, PageSize: 1024})
	if err != nil {
		t.Fatal(err)
	}
	if err := eng.Close(); err != nil {
		t.Fatal(err)
	}
	if err := eng.Insert(RID{Key: 1}, nil); !errors.Is(err, ErrClosed) {
		t.Fatalf("insert after close err=%v want ErrClosed", err)
	}
	if _, _, err := eng.Get(RID{Key: 1}); !errors.Is(err, ErrClosed) {
		t.Fatalf("get after close err=%v want ErrClosed", err)
	}
}

func TestInvalidConfig(t *testing.T) {
	if _, err := NewEngine(EngineConfig{PageSize: 64}); !errors.Is(err, ErrInvalidConfig) {
		t.Fatalf("tiny page config err=%v want ErrInvalidConfig", err)
	}
}
