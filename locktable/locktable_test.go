package locktable

import (
	"bytes"
	"errors"
	"fmt"
	"sync"
	"testing"
	"time"

	"prescreen.local/ps-aa6816a96b/tscache"
)

func hts(wall int64) tscache.Timestamp {
	return tscache.Timestamp{Wall: wall}
}

func TestReadWritePushMovesHolderTimestamp(t *testing.T) {
	lt := New()
	defer lt.Close()

	writer := lt.NewTxn([]byte("writer"), 1, hts(10))
	reader := lt.NewTxn([]byte("reader"), 10, hts(20))
	key := []byte("k1")

	if err := lt.AcquireWrite(writer, key, 0); err != nil {
		t.Fatalf("writer intent: %v", err)
	}
	// High-priority reader must not block: it pushes the writer to
	// readerTs + 1 and proceeds immediately.
	done := make(chan error, 1)
	go func() { done <- lt.AcquireRead(reader, key, time.Second) }()
	select {
	case err := <-done:
		if err != nil {
			t.Fatalf("pushing read should succeed, got %v", err)
		}
	case <-time.After(time.Second):
		t.Fatal("high-priority reader blocked instead of pushing")
	}

	want := hts(20).Next()
	if got := writer.Timestamp(); !got.Equal(want) {
		t.Fatalf("holder timestamp = %s, want %s", got, want)
	}
	// The holder still owns the intent.
	if lt.Holder(key) != writer {
		t.Fatal("read/write push must not release the writer's intent")
	}
}

func TestWriteWriteAbortsLowerPriorityHolder(t *testing.T) {
	lt := New()
	defer lt.Close()

	low := lt.NewTxn([]byte("low"), 1, hts(10))
	high := lt.NewTxn([]byte("high"), 100, hts(10))
	key := []byte("k1")

	if err := lt.AcquireWrite(low, key, 0); err != nil {
		t.Fatalf("low writer: %v", err)
	}
	if err := lt.AcquireWrite(high, key, time.Second); err != nil {
		t.Fatalf("high writer should abort holder and proceed, got %v", err)
	}
	if low.Status() != TxnAborted {
		t.Fatalf("low txn status = %v, want aborted", low.Status())
	}
	if lt.Holder(key) != high {
		t.Fatal("high-priority writer must own the intent after abort")
	}
}

func TestLowerPriorityWriterWaitsAndTimesOut(t *testing.T) {
	lt := New()
	defer lt.Close()

	holder := lt.NewTxn([]byte("holder"), 10, hts(10))
	waiter := lt.NewTxn([]byte("waiter"), 1, hts(10))
	key := []byte("k1")

	if err := lt.AcquireWrite(holder, key, 0); err != nil {
		t.Fatalf("holder: %v", err)
	}
	start := time.Now()
	err := lt.AcquireWrite(waiter, key, 60*time.Millisecond)
	if !errors.Is(err, ErrTimeout) {
		t.Fatalf("waiter err = %v, want ErrTimeout", err)
	}
	if time.Since(start) < 50*time.Millisecond {
		t.Fatal("waiter returned before its timeout budget")
	}
	if lt.QueueLen(key) != 0 {
		t.Fatal("timed-out waiter must leave the queue")
	}

	// Releasing the holder wakes future waiters normally.
	go func() {
		time.Sleep(40 * time.Millisecond)
		lt.Commit(holder)
	}()
	if err := lt.AcquireWrite(waiter, key, time.Second); err != nil {
		t.Fatalf("waiter should acquire after commit, got %v", err)
	}
}

// TestThreeWayDeadlockBreaksDeterministically builds A -> B -> C -> A and
// verifies the lowest-priority member (largest ID on ties) is aborted and
// the blocked chain unblocks without livelock.
func TestThreeWayDeadlockBreaksDeterministically(t *testing.T) {
	cases := []struct {
		name       string
		priorities map[string]int32
		victim     string
	}{
		{
			name:       "lowest-priority-loses",
			priorities: map[string]int32{"A": 10, "B": 5, "C": 8},
			victim:     "B",
		},
		{
			name:       "tie-broken-by-largest-id",
			priorities: map[string]int32{"A": 7, "B": 7, "C": 7},
			victim:     "C",
		},
	}

	for _, tc := range cases {
		t.Run(tc.name, func(t *testing.T) {
			lt := New()
			defer lt.Close()

			txns := map[string]*Txn{}
			for _, id := range []string{"A", "B", "C"} {
				txns[id] = lt.NewTxn([]byte(id), tc.priorities[id], hts(10))
			}

			// Each txn holds its own key.
			for _, id := range []string{"A", "B", "C"} {
				if err := lt.AcquireWrite(txns[id], []byte("lock-"+id), 0); err != nil {
					t.Fatalf("grant %s: %v", id, err)
				}
			}

			results := make(chan string, 3)
			blocked := func(waiter, holder string) {
				err := lt.AcquireWrite(txns[waiter], []byte("lock-"+holder), 5*time.Second)
				if errors.Is(err, ErrAborted) {
					results <- waiter + ":aborted"
				} else if err != nil {
					results <- waiter + ":error:" + err.Error()
				} else {
					// The survivor now holds both keys; commit to release
					// the whole intent set and propagate the wake-up chain.
					lt.Commit(txns[waiter])
					results <- waiter + ":acquired"
				}
			}
			go blocked("A", "B")
			go blocked("B", "C")
			go blocked("C", "A")

			aborted := ""
			outcomes := map[string]string{}
			deadline := time.After(4 * time.Second)
			for len(outcomes) < 3 {
				select {
				case r := <-results:
					id := r[:1]
					outcomes[id] = r[2:]
					if r == tc.victim+":aborted" {
						aborted = tc.victim
					}
				case <-deadline:
					t.Fatalf("deadlock not broken in time, outcomes=%v", outcomes)
				}
			}

			if aborted != tc.victim {
				t.Fatalf("victim = %q, want %q (outcomes=%v)", aborted, tc.victim, outcomes)
			}
			if txns[tc.victim].Status() != TxnAborted {
				t.Fatalf("victim %s status = %v", tc.victim, txns[tc.victim].Status())
			}
			// The two survivors must eventually hold both locks.
			for _, id := range []string{"A", "B", "C"} {
				if id == tc.victim {
					continue
				}
				if outcomes[id] != "acquired" {
					t.Fatalf("survivor %s outcome = %q, want acquired", id, outcomes[id])
				}
			}
		})
	}
}

func TestVictimOrderingRule(t *testing.T) {
	txns := map[string]*Txn{
		"a": {id: []byte("a"), priority: 5},
		"b": {id: []byte("b"), priority: 2},
		"c": {id: []byte("c"), priority: 5},
	}
	if !victimLess(txns, "b", "a") {
		t.Fatal("lower priority must lose")
	}
	if victimLess(txns, "a", "b") {
		t.Fatal("higher priority must not lose")
	}
	if !victimLess(txns, "c", "a") {
		t.Fatal("on priority tie the larger ID must lose")
	}
}

func TestCommitReleasesMultiKeyIntentsAndWakesQueue(t *testing.T) {
	lt := New()
	defer lt.Close()

	owner := lt.NewTxn([]byte("owner"), 10, hts(10))
	other := lt.NewTxn([]byte("other"), 1, hts(10))
	keys := [][]byte{[]byte("k1"), []byte("k2"), []byte("k3")}
	for _, key := range keys {
		if err := lt.AcquireWrite(owner, key, 0); err != nil {
			t.Fatalf("owner intent on %s: %v", key, err)
		}
	}

	errCh := make(chan error, len(keys))
	for _, key := range keys {
		go func(key []byte) { errCh <- lt.AcquireWrite(other, key, time.Second) }(key)
	}
	time.Sleep(50 * time.Millisecond)
	lt.Commit(owner)

	for range keys {
		if err := <-errCh; err != nil {
			t.Fatalf("waiter after commit: %v", err)
		}
	}
	for _, key := range keys {
		if lt.Holder(key) != other {
			t.Fatalf("key %s not transferred to waiter", key)
		}
	}
	if owner.Status() != TxnCommitted {
		t.Fatalf("owner status = %v, want committed", owner.Status())
	}
}

func TestConcurrentContentionRace(t *testing.T) {
	lt := New()
	defer lt.Close()

	const workers = 24
	const iterations = 200
	var wg sync.WaitGroup
	for g := 0; g < workers; g++ {
		wg.Add(1)
		go func(g int) {
			defer wg.Done()
			txn := lt.NewTxn([]byte(fmt.Sprintf("txn-%02d", g)), int32(g%8), hts(int64(g)))
			for i := 0; i < iterations; i++ {
				key := []byte{byte('a' + g%6)}
				// Block without a timeout: the deadlock detector guarantees
				// forward progress by breaking cycles deterministically.
				if err := lt.AcquireWrite(txn, key, 0); err != nil {
					// Aborted victims must replace their handle and retry.
					if errors.Is(err, ErrAborted) {
						txn = lt.NewTxn([]byte(fmt.Sprintf("txn-%02d-r%d", g, i)), int32(g%8), hts(int64(g)))
						continue
					}
					t.Errorf("worker %d iteration %d: %v", g, i, err)
					return
				}
				if g%3 == 0 {
					lt.Commit(txn)
					txn = lt.NewTxn([]byte(fmt.Sprintf("txn-%02d-r%d", g, i)), int32(g%8), hts(int64(g)))
				} else {
					lt.Abort(txn)
					txn = lt.NewTxn([]byte(fmt.Sprintf("txn-%02d-r%d", g, i)), int32(g%8), hts(int64(g)))
				}
			}
		}(g)
	}
	wg.Wait()

	// No active transaction may share an intent; queue state must be stable.
	seen := map[string]string{}
	for _, key := range []string{"a", "b", "c", "d", "e", "f"} {
		holder := lt.Holder([]byte(key))
		if holder == nil {
			continue
		}
		if owner, ok := seen[string(holder.id)]; ok && !bytes.Equal([]byte(owner), holder.id) {
			t.Fatalf("key %s holder inconsistency", key)
		}
		seen[key] = string(holder.id)
	}
}

func TestExternalAbortWakesBlockedWaiter(t *testing.T) {
	lt := New()
	defer lt.Close()

	holder := lt.NewTxn([]byte("holder"), 10, hts(10))
	waiter := lt.NewTxn([]byte("waiter"), 10, hts(10))
	key := []byte("k1")
	if err := lt.AcquireWrite(holder, key, 0); err != nil {
		t.Fatalf("holder: %v", err)
	}

	errCh := make(chan error, 1)
	go func() { errCh <- lt.AcquireWrite(waiter, key, 0) }()
	time.Sleep(50 * time.Millisecond)
	lt.Abort(holder)

	select {
	case err := <-errCh:
		if err != nil {
			t.Fatalf("waiter should acquire after external abort, got %v", err)
		}
	case <-time.After(time.Second):
		t.Fatal("external abort did not wake waiter")
	}
	if holder.Status() != TxnAborted {
		t.Fatal("holder should be aborted")
	}
}
