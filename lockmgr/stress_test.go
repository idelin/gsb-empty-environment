package lockmgr_test

import (
	"context"
	"errors"
	"fmt"
	"math/rand"
	"sync"
	"sync/atomic"
	"testing"
	"time"

	"prescreen.local/ps-e1140dc2c0/lockmgr"
)

// runRandomTx executes one randomized Strict 2PL transaction body: 1..3
// distinct keys, each either a plain S/X acquisition or an S-then-X upgrade
// on the same key. The caller owns Commit/retry policy.
func runRandomTx(ctx context.Context, rng *rand.Rand, txn *lockmgr.Txn, keys []string) error {
	opCount := 1 + rng.Intn(3)
	picked := rng.Perm(len(keys))[:opCount]
	for _, keyIndex := range picked {
		key := keys[keyIndex]
		if rng.Float64() < 0.45 {
			if err := txn.LockShared(ctx, key); err != nil {
				return err
			}
			if err := txn.Upgrade(ctx, key); err != nil {
				return err
			}
			continue
		}
		mode := lockmgr.Shared
		if rng.Intn(2) == 0 {
			mode = lockmgr.Exclusive
		}
		if err := txn.Lock(ctx, key, mode); err != nil {
			return err
		}
	}
	return nil
}

// runStressWorkers drives workers transactions through mgr with timestamp
// preserving restarts and returns aggregate counters. A background inspector
// continuously validates lock-table invariants.
func runStressWorkers(t *testing.T, mgr *lockmgr.Manager, workers, txnsPerWorker int, keys []string, watchdog time.Duration, seedBase int64) (commits, aborts, retries int64) {
	t.Helper()
	ctx, cancel := context.WithTimeout(context.Background(), watchdog)
	defer cancel()

	var fatalMu sync.Mutex
	var fatalErr error
	fail := func(err error) {
		t.Helper()
		fatalMu.Lock()
		if fatalErr == nil {
			fatalErr = err
		}
		fatalMu.Unlock()
	}

	stopInspector := make(chan struct{})
	inspectorDone := make(chan struct{})
	go func() {
		defer close(inspectorDone)
		ticker := time.NewTicker(2 * time.Millisecond)
		defer ticker.Stop()
		for {
			select {
			case <-stopInspector:
				return
			case <-ticker.C:
				if err := mgr.DebugCheck(); err != nil {
					fail(err)
					return
				}
			}
		}
	}()

	var commitCount, abortCount, retryCount atomic.Int64
	var wg sync.WaitGroup
	for worker := 0; worker < workers; worker++ {
		wg.Add(1)
		go func(workerID int) {
			defer wg.Done()
			rng := rand.New(rand.NewSource(seedBase + int64(workerID)*7919))
			for iteration := 0; iteration < txnsPerWorker; iteration++ {
				txn := mgr.Begin()
				originalTS := txn.Timestamp()
				for attempt := 0; ; attempt++ {
					err := runRandomTx(ctx, rng, txn, keys)
					if err == nil {
						err = txn.Commit()
					}
					if err == nil {
						commitCount.Add(1)
						break
					}
					if !errors.Is(err, lockmgr.ErrAborted) {
						fail(fmt.Errorf("worker=%d iteration=%d: non-abort error: %w", workerID, iteration, err))
						return
					}
					abortCount.Add(1)
					if txn.Timestamp() != originalTS {
						fail(fmt.Errorf("timestamp changed across restart: %d -> %d", originalTS, txn.Timestamp()))
						return
					}
					if err := txn.Restart(); err != nil {
						fail(fmt.Errorf("restart failed: %w", err))
						return
					}
					retryCount.Add(1)
					if attempt > 100000 {
						fail(errors.New("transaction exceeded 100000 retries (livelock?)"))
						return
					}
					if err := ctx.Err(); err != nil {
						fail(fmt.Errorf("watchdog expired: %w", err))
						return
					}
				}
			}
		}(worker)
	}
	wg.Wait()
	close(stopInspector)
	<-inspectorDone

	if fatalErr != nil {
		t.Fatalf("stress workload failed: %v", fatalErr)
	}
	if err := mgr.DebugCheck(); err != nil {
		t.Fatalf("final invariant check: %v", err)
	}
	for _, snap := range mgr.Snapshot() {
		if len(snap.Holders) != 0 || len(snap.Waiters) != 0 {
			t.Fatalf("aborted/committed resources not fully cleaned on %q: %+v", snap.Key, snap)
		}
	}
	return commitCount.Load(), abortCount.Load(), retryCount.Load()
}

// TestStress_RandomCrossAccess runs many threads performing randomized
// cross-key S/X accesses with frequent S->X upgrades under both protocols.
// Completion within the watchdog proves zero deadlock and zero lost wakeup;
// the inspector and final snapshot prove invariants and 100% cleanup.
func TestStress_RandomCrossAccess(t *testing.T) {
	workers, txnsPerWorker, watchdog := 16, 150, 90*time.Second
	if testing.Short() {
		workers, txnsPerWorker, watchdog = 6, 40, 30*time.Second
	}
	keys := []string{"k0", "k1", "k2", "k3", "k4"}

	for _, policy := range []lockmgr.Policy{lockmgr.WaitDie, lockmgr.WoundWait} {
		policy := policy
		t.Run(policy.String(), func(t *testing.T) {
			mgr := lockmgr.NewManager(policy)
			commits, aborts, retries := runStressWorkers(t, mgr, workers, txnsPerWorker, keys, watchdog, 20261205)

			if want := int64(workers * txnsPerWorker); commits != want {
				t.Fatalf("commits=%d, want %d", commits, want)
			}
			stats := mgr.Stats()
			t.Logf("policy=%s commits=%d aborts=%d restarts=%d stats={started=%d dies=%d wounds=%d waits=%d upgrades=%d maxQueue=%d}",
				policy, commits, aborts, retries, stats.Started, stats.Dies, stats.Wounds,
				stats.Waits, stats.UpgradesGranted, stats.MaxQueueDepth)

			// The workload is deliberately contention-heavy; both protocols
			// must have exercised their abort path.
			if aborts == 0 {
				t.Fatalf("expected protocol aborts under high contention, got none (stats=%+v)", stats)
			}
			switch policy {
			case lockmgr.WaitDie:
				if stats.Dies == 0 || stats.Wounds != 0 {
					t.Fatalf("Wait-Die stats mismatch: dies=%d wounds=%d", stats.Dies, stats.Wounds)
				}
			case lockmgr.WoundWait:
				if stats.Wounds == 0 || stats.Dies != 0 {
					t.Fatalf("Wound-Wait stats mismatch: wounds=%d dies=%d", stats.Wounds, stats.Dies)
				}
			}
		})
	}
}

// TestStress_ConcurrentUpgradeStorm hammers the specific case of many
// transactions concurrently upgrading S -> X on a small key set, the
// multi-transaction upgrade conflict the queue priority and timestamp rules
// must resolve.
func TestStress_ConcurrentUpgradeStorm(t *testing.T) {
	workers, rounds, watchdog := 20, 80, 60*time.Second
	if testing.Short() {
		workers, rounds, watchdog = 8, 20, 30*time.Second
	}
	keys := []string{"u0", "u1", "u2"}

	for _, policy := range []lockmgr.Policy{lockmgr.WaitDie, lockmgr.WoundWait} {
		policy := policy
		t.Run(policy.String(), func(t *testing.T) {
			mgr := lockmgr.NewManager(policy)
			ctx, cancel := context.WithTimeout(context.Background(), watchdog)
			defer cancel()

			var abortCount atomic.Int64
			var fatalMu sync.Mutex
			var fatalErr error
			fail := func(err error) {
				fatalMu.Lock()
				if fatalErr == nil {
					fatalErr = err
				}
				fatalMu.Unlock()
			}

			var wg sync.WaitGroup
			for worker := 0; worker < workers; worker++ {
				wg.Add(1)
				go func(workerID int) {
					defer wg.Done()
					rng := rand.New(rand.NewSource(9000 + int64(workerID)*104729))
					for round := 0; round < rounds; round++ {
						txn := mgr.Begin()
						originalTS := txn.Timestamp()
						for attempt := 0; ; attempt++ {
							key := keys[rng.Intn(len(keys))]
							err := txn.LockShared(ctx, key)
							if err == nil {
								err = txn.Upgrade(ctx, key)
							}
							if err == nil {
								err = txn.Commit()
							}
							if err == nil {
								break
							}
							if !errors.Is(err, lockmgr.ErrAborted) {
								fail(fmt.Errorf("upgrade storm worker=%d round=%d: %w", workerID, round, err))
								return
							}
							abortCount.Add(1)
							if txn.Timestamp() != originalTS {
								fail(fmt.Errorf("upgrade storm timestamp drift %d -> %d", originalTS, txn.Timestamp()))
								return
							}
							if err := txn.Restart(); err != nil {
								fail(err)
								return
							}
							if attempt > 100000 {
								fail(errors.New("upgrade storm retry limit exceeded"))
								return
							}
							if err := ctx.Err(); err != nil {
								fail(err)
								return
							}
						}
					}
				}(worker)
			}
			wg.Wait()

			if fatalErr != nil {
				t.Fatalf("upgrade storm failed: %v", fatalErr)
			}
			mustDebugCheck(t, mgr)
			assertEmpty(t, mgr)

			stats := mgr.Stats()
			t.Logf("upgrade storm %s: aborts=%d upgradesGranted=%d stats=%+v",
				policy, abortCount.Load(), stats.UpgradesGranted, stats)
			if abortCount.Load() == 0 {
				t.Fatal("expected concurrent upgrade conflicts to produce aborts")
			}
			if stats.UpgradesGranted == 0 {
				t.Fatal("expected some upgrades to be granted")
			}
		})
	}
}

// TestStress_AbortCleanupAccounting runs a smaller workload and cross-checks
// that every aborted transaction's locks are gone by enumerating holder
// timestamps against the manager state after the run.
func TestStress_AbortCleanupAccounting(t *testing.T) {
	for _, policy := range []lockmgr.Policy{lockmgr.WaitDie, lockmgr.WoundWait} {
		policy := policy
		t.Run(policy.String(), func(t *testing.T) {
			mgr := lockmgr.NewManager(policy)
			commits, aborts, _ := runStressWorkers(t, mgr, 8, 60, []string{"c0", "c1", "c2"}, 45*time.Second, 777)
			if commits != 8*60 {
				t.Fatalf("commits=%d", commits)
			}
			stats := mgr.Stats()
			if policy == lockmgr.WaitDie && stats.Dies != uint64(aborts) {
				// Every abort in this policy must be a Die (user aborts are
				// not used by the workload).
				t.Fatalf("dies=%d but abort counter=%d", stats.Dies, aborts)
			}
			if policy == lockmgr.WoundWait && stats.Wounds != uint64(aborts) {
				t.Fatalf("wounds=%d but abort counter=%d", stats.Wounds, aborts)
			}
			if stats.UserAborts != 0 {
				t.Fatalf("workload must not issue user aborts, got %d", stats.UserAborts)
			}
		})
	}
}
