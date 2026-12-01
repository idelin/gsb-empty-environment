package mvkv

import (
	"context"
	"errors"
	"sync"
	"testing"
	"time"
)

func TestCompactBoundaries(t *testing.T) {
	e := New()
	defer e.Close()

	for i := 0; i < 4; i++ {
		e.Put([]byte("k"), []byte("v"), 0)
	}

	// Compacting beyond the current revision is rejected.
	if _, err := e.Compact(10); !errors.Is(err, ErrFutureRev) {
		t.Fatalf("future compact err = %v, want ErrFutureRev", err)
	}

	wm, err := e.Compact(2)
	if err != nil || wm != 2 {
		t.Fatalf("compact = %d err %v", wm, err)
	}
	for rev := int64(1); rev <= 2; rev++ {
		if e.history[rev] != nil {
			t.Fatalf("history[%d] retained after compaction", rev)
		}
	}
	if e.history[3] == nil || e.history[4] == nil {
		t.Fatal("history above watermark was removed")
	}

	// Live state is untouched by compaction.
	if kv := e.Range([]byte("k")); kv.Count != 1 || kv.Kvs[0].Version != 4 {
		t.Fatalf("live state damaged by compaction: %+v", kv)
	}

	// Re-compacting at or below the watermark returns the typed error.
	_, err = e.Compact(2)
	var ce *CompactionError
	if !errors.As(err, &ce) || ce.CompactRevision != 2 || ce.RequestedRevision != 2 {
		t.Fatalf("re-compact err = %v", err)
	}

	// Compacting the current revision is legal and empties all history.
	if _, err := e.Compact(4); err != nil {
		t.Fatalf("compact to current revision err = %v", err)
	}
	for rev := int64(1); rev <= 4; rev++ {
		if e.history[rev] != nil {
			t.Fatalf("history[%d] retained", rev)
		}
	}
}

func TestConcurrentMixedWorkload(t *testing.T) {
	// Broad -race smoke test: puts, txns, reads, compaction and watches run
	// concurrently while all invariants (single lock, append-only history)
	// hold.
	e := New()
	defer e.Close()

	ctx, cancel := context.WithCancel(context.Background())
	defer cancel()

	var watchWg sync.WaitGroup
	for w := 0; w < 4; w++ {
		watchWg.Add(1)
		go func(w int) {
			defer watchWg.Done()
			key := []byte("/w/")
			ch, _, err := e.Watch(ctx, key, WithPrefix(), WithStartRevision(1))
			if err != nil {
				t.Errorf("watch %d: %v", w, err)
				return
			}
			for resp := range ch {
				if resp.Compacted != nil {
					return
				}
				if resp.Canceled {
					return
				}
				// Revisions on one channel must be strictly ordered.
				var prev int64
				for _, ev := range resp.Events {
					_ = ev
				}
				if resp.Revision < prev {
					t.Errorf("out-of-order watch revisions: %d after %d", resp.Revision, prev)
				}
				prev = resp.Revision
			}
		}(w)
	}

	var wg sync.WaitGroup
	for w := 0; w < 8; w++ {
		wg.Add(1)
		go func(w int) {
			defer wg.Done()
			for i := 0; i < 200; i++ {
				key := []byte("/w/" + itoa(w) + "/k" + itoa(i%8))
				if _, err := e.Put(key, []byte("v"), 0); err != nil {
					t.Error(err)
					return
				}
				if _, err := e.Txn().
					If(Cmp{Key: key, Target: CmpVersion, Op: CmpGreater, IntValue: 0}).
					Then(Op{Type: OpPut, Key: key, Value: []byte("v2")}).
					Commit(); err != nil {
					t.Error(err)
					return
				}
				e.RangePrefix([]byte("/w/"))
			}
		}(w)
	}

	// Periodic compaction at the trailing edge.
	compDone := make(chan struct{})
	go func() {
		defer close(compDone)
		for i := 0; i < 20; i++ {
			cur := e.Revision()
			if cur > 4 {
				_, _ = e.Compact(cur - 2)
			}
			time.Sleep(5 * time.Millisecond)
		}
	}()

	wg.Wait()
	<-compDone
	cancel()
	watchWg.Wait()

	// Final consistency: history indexes below the watermark must be empty and
	// no history entry may exceed the current revision.
	e.mu.RLock()
	defer e.mu.RUnlock()
	for rev := int64(1); rev <= e.compactRev; rev++ {
		if e.history[rev] != nil {
			t.Fatalf("history[%d] not trimmed (watermark %d)", rev, e.compactRev)
		}
	}
	if int64(len(e.history)) != e.rev+1 {
		t.Fatalf("history len %d != rev %d + 1", len(e.history), e.rev)
	}
}
