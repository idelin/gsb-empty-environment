package deltamain

import (
	"errors"
	"fmt"
	"sync"
	"sync/atomic"
	"testing"
)

// shadowVersion is one committed value/delete at a logical timestamp.
type shadowVersion struct {
	ts     int64
	delete bool
	value  []byte
}

// shadowKV is a serialized in-memory MVCC model used as the oracle.
type shadowKV struct {
	mu     sync.Mutex
	clock  int64
	latest map[string]int64
	hist   map[string][]shadowVersion
}

func newShadowKV() *shadowKV {
	return &shadowKV{
		latest: make(map[string]int64),
		hist:   make(map[string][]shadowVersion),
	}
}

func (s *shadowKV) read(key string, readTS int64) ([]byte, bool) {
	s.mu.Lock()
	defer s.mu.Unlock()
	var found *shadowVersion
	versions := s.hist[key]
	for i := range versions {
		v := &versions[i]
		if v.ts <= readTS && (found == nil || v.ts > found.ts) {
			found = v
		}
	}
	if found == nil || found.delete {
		return nil, false
	}
	return append([]byte(nil), found.value...), true
}

func (s *shadowKV) scan(readTS int64) map[string][]byte {
	s.mu.Lock()
	keys := make([]string, 0, len(s.hist))
	for k := range s.hist {
		keys = append(keys, k)
	}
	s.mu.Unlock()

	out := make(map[string][]byte)
	for _, k := range keys {
		if v, ok := s.read(k, readTS); ok {
			out[k] = v
		}
	}
	return out
}

// commit records a transaction in the oracle using the commit timestamp
// the store itself allocated. Conflict checks already happened in the
// store, so only successful commits reach this method.
func (s *shadowKV) commit(commitTS int64, ops map[string]txnMutation) {
	s.mu.Lock()
	defer s.mu.Unlock()
	for k, op := range ops {
		s.latest[k] = commitTS
		s.hist[k] = append(s.hist[k], shadowVersion{
			ts:     commitTS,
			delete: op.kind == mutDelete,
			value:  append([]byte(nil), op.value...),
		})
	}
	if commitTS > s.clock {
		s.clock = commitTS
	}
}

// TestConcurrentChurnWithMerges runs high-frequency random
// inserts/updates/deletes, long-lived cross-snapshot readers and
// repeated merges simultaneously. Every committed transaction is
// replayed against an MVCC oracle and every read is compared to it.
func TestConcurrentChurnWithMerges(t *testing.T) {
	const (
		keySpace     = 64
		writers      = 6
		readers      = 4
		mergers      = 1
		opsPerWriter = 400
	)

	db := New()
	defer db.Close()
	shadow := newShadowKV()

	var stop atomic.Bool
	var failures atomic.Int64
	var wg sync.WaitGroup
	// obsMu orders store commits against snapshot+oracle observations so
	// the oracle is always evaluated at a quiescent boundary matching
	// the snapshot's read watermark.
	var obsMu sync.Mutex

	recordFailure := func(format string, args ...any) {
		failures.Add(1)
		t.Errorf(format, args...)
	}

	// Writers: random puts, updates and deletes with optimistic retry.
	for w := 0; w < writers; w++ {
		wg.Add(1)
		go func(id int) {
			defer wg.Done()
			rng := newRng(int64(id)*1000 + 7)
			for i := 0; i < opsPerWriter; i++ {
				if stop.Load() {
					return
				}
				key := fmt.Sprintf("k%03d", rng()%keySpace)
				mode := rng() % 10

				txn := db.Begin()
				ops := make(map[string]txnMutation)

				switch {
				case mode < 6: // put/update
					value := []byte(fmt.Sprintf("w%d-n%d", id, i))
					txn.Put(key, value)
					ops[key] = txnMutation{kind: mutPut, value: value}
				case mode < 9: // delete
					txn.Delete(key)
					ops[key] = txnMutation{kind: mutDelete}
				default: // delete then re-insert inside one transaction
					txn.Delete(key)
					txn.Put(key, []byte("reborn"))
					ops[key] = txnMutation{kind: mutPut, value: []byte("reborn")}
				}

				obsMu.Lock()
				commitTS, err := txn.Commit()
				if errors.Is(err, ErrConflict) {
					obsMu.Unlock()
					continue
				}
				if err != nil {
					obsMu.Unlock()
					recordFailure("commit error: %v", err)
					return
				}
				shadow.commit(commitTS, ops)
				obsMu.Unlock()
			}
		}(w)
	}

	// Readers: pin snapshots, sleep, then validate point reads and full
	// scans against the oracle using their frozen read watermark.
	for r := 0; r < readers; r++ {
		wg.Add(1)
		go func(id int) {
			defer wg.Done()
			rng := newRng(int64(id)*2000 + 13)
			for i := 0; i < 150; i++ {
				if stop.Load() {
					return
				}
				obsMu.Lock()
				snap := db.Snapshot()
				readTS := snap.ReadTS()

				// Point reads across a random subset of keys.
				for j := 0; j < 12; j++ {
					key := fmt.Sprintf("k%03d", rng()%keySpace)
					got, gotOK := snap.Get(key)
					want, wantOK := shadow.read(key, readTS)
					if gotOK != wantOK || (gotOK && string(got) != string(want)) {
						recordFailure("read mismatch key=%s ts=%d store=%q,%v oracle=%q,%v",
							key, readTS, got, gotOK, want, wantOK)
					}
				}

				oracleScan := shadow.scan(readTS)
				obsMu.Unlock()

				// Full scan must match and never duplicate a key. The
				// snapshot is pinned, so this runs safely without obsMu.
				storeScan := snap.Scan()
				if len(storeScan) != len(oracleScan) {
					recordFailure("scan count mismatch ts=%d store=%d oracle=%d",
						readTS, len(storeScan), len(oracleScan))
				} else {
					for k, v := range oracleScan {
						gv, ok := storeScan[k]
						if !ok || string(gv) != string(v) {
							recordFailure("scan mismatch key=%s store=%q oracle=%q", k, gv, v)
						}
					}
				}
				snap.Close()
			}
		}(r)
	}

	// Merger: keep rotating the sandwich topology.
	for m := 0; m < mergers; m++ {
		wg.Add(1)
		go func() {
			defer wg.Done()
			for i := 0; i < 60; i++ {
				if stop.Load() {
					return
				}
				if _, err := db.Merge(nil); err != nil &&
					!errors.Is(err, ErrMergeInProgress) && !errors.Is(err, ErrClosed) {
					recordFailure("merge error: %v", err)
					return
				}
			}
		}()
	}

	wg.Wait()
	stop.Store(true)

	if failures.Load() != 0 {
		t.Fatalf("concurrent consistency failures: %d", failures.Load())
	}

	// Final deterministic reconciliation at the newest watermark.
	final := db.Snapshot()
	defer final.Close()
	oracleFinal := shadow.scan(final.ReadTS())
	storeFinal := final.Scan()
	if len(storeFinal) != len(oracleFinal) {
		t.Fatalf("final count store=%d oracle=%d", len(storeFinal), len(oracleFinal))
	}
	for k, v := range oracleFinal {
		gv, ok := storeFinal[k]
		if !ok || string(gv) != string(v) {
			t.Fatalf("final mismatch key=%s store=%q oracle=%q", k, gv, v)
		}
	}
}

// TestNoDoubleVisibilityUnderMerge ensures a key updated during a merge
// is exposed exactly once even while the old main row still exists.
func TestNoDoubleVisibilityUnderMerge(t *testing.T) {
	db := New()
	defer db.Close()

	for i := 0; i < 30; i++ {
		mustCommit(t, db, func(tx *Txn) {
			tx.Put(key(i), []byte("base"))
		})
	}
	if _, err := db.Merge(nil); err != nil {
		t.Fatalf("first merge: %v", err)
	}

	_, err := db.Merge(func() {
		for i := 0; i < 30; i++ {
			idx := i
			mustCommit(t, db, func(tx *Txn) {
				tx.Put(key(idx), []byte("fresh"))
			})
			if idx%3 == 0 {
				mustCommit(t, db, func(tx *Txn) { tx.Delete(key(idx)) })
			}
		}
	})
	if err != nil {
		t.Fatalf("second merge: %v", err)
	}

	snap := db.Snapshot()
	defer snap.Close()
	seen := snap.Scan()
	if len(seen) != 20 {
		t.Fatalf("visible keys = %d want 20", len(seen))
	}
	for k, v := range seen {
		if string(v) != "fresh" {
			t.Fatalf("key %s has stale value %q", k, v)
		}
	}
	for i := 0; i < 30; i += 3 {
		if snap.Has(key(i)) {
			t.Fatalf("deleted key %q resurrected", key(i))
		}
	}
}

// newRng is a tiny deterministic xorshift PRNG (stdlib only, no math/rand
// global seeding concerns).
func newRng(seed int64) func() int64 {
	x := seed
	if x == 0 {
		x = 1
	}
	return func() int64 {
		x ^= x << 13
		x ^= x >> 7
		x ^= x << 17
		if x < 0 {
			return -x
		}
		return x
	}
}
