package deltamain

import (
	"sync"
	"sync/atomic"
	"testing"
	"time"
)

func TestAutoMergeRunsInBackground(t *testing.T) {
	db := New()
	db.AutoMerge(5 * time.Millisecond)

	var stop atomic.Bool
	var wg sync.WaitGroup
	wg.Add(1)
	go func() {
		defer wg.Done()
		i := 0
		for !stop.Load() {
			idx := i
			mustCommit(t, db, func(tx *Txn) {
				tx.Put(key(idx), []byte(val(idx)))
			})
			i++
		}
	}()

	deadline := time.Now().Add(2 * time.Second)
	for time.Now().Before(deadline) {
		if db.Stats().MergesCompleted >= 2 && db.Stats().MainLiveRows > 0 {
			break
		}
		time.Sleep(5 * time.Millisecond)
	}
	stop.Store(true)
	wg.Wait()

	st := db.Stats()
	if st.MergesCompleted < 2 {
		t.Fatalf("auto merges = %d want >= 2", st.MergesCompleted)
	}

	snap := db.Snapshot()
	defer snap.Close()
	// Every written key remains readable exactly once after churn.
	if got := snap.Count(); int64(got) != st.LogicalClock {
		t.Fatalf("count after auto merges = %d want %d", got, st.LogicalClock)
	}

	if err := db.Close(); err != nil {
		t.Fatalf("close: %v", err)
	}
	// Operations after Close report the sentinel error rather than block.
	tx := db.Begin()
	tx.Put("x", []byte("y"))
	if _, err := tx.Commit(); err != ErrClosed {
		t.Fatalf("post-close commit err = %v want ErrClosed", err)
	}
}

func TestColumnarDictionaryEncoding(t *testing.T) {
	db := New()
	defer db.Close()

	// Many rows sharing a small set of payloads exercise compression.
	for i := 0; i < 50; i++ {
		mustCommit(t, db, func(tx *Txn) {
			tx.Put(key(i), []byte("shared"))
		})
	}
	if _, err := db.Merge(nil); err != nil {
		t.Fatalf("merge: %v", err)
	}
	seg := db.CurrentView().main
	if seg == nil || seg.Rows() != 50 {
		t.Fatalf("segment rows = %v want 50", seg)
	}
	if seg.DictionarySize() != 1 {
		t.Fatalf("dictionary size = %d want 1 (all values identical)", seg.DictionarySize())
	}
}
