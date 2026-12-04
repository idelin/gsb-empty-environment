package lockmgr_test

import (
	"context"
	"errors"
	"testing"
	"time"

	"prescreen.local/ps-e1140dc2c0/lockmgr"
)

const testWatchdog = 20 * time.Second

// testContext returns a context that fails fast (via deadline) if a lock call
// hangs, which turns a lost-wakeup/deadlock bug into a test failure.
func testContext(t *testing.T) (context.Context, context.CancelFunc) {
	t.Helper()
	return context.WithTimeout(context.Background(), testWatchdog)
}

func waitUntil(t *testing.T, timeout time.Duration, cond func() bool) {
	t.Helper()
	deadline := time.Now().Add(timeout)
	for time.Now().Before(deadline) {
		if cond() {
			return
		}
		time.Sleep(time.Millisecond)
	}
	t.Fatalf("condition was not met within %v", timeout)
}

func snapshotKey(t *testing.T, m *lockmgr.Manager, key string) lockmgr.KeySnapshot {
	t.Helper()
	for _, snap := range m.Snapshot() {
		if snap.Key == key {
			return snap
		}
	}
	return lockmgr.KeySnapshot{Key: key}
}

func mustDebugCheck(t *testing.T, m *lockmgr.Manager) {
	t.Helper()
	if err := m.DebugCheck(); err != nil {
		t.Fatalf("manager invariant check failed: %v", err)
	}
}

func assertEmpty(t *testing.T, m *lockmgr.Manager) {
	t.Helper()
	for _, snap := range m.Snapshot() {
		if len(snap.Holders) != 0 || len(snap.Waiters) != 0 {
			t.Fatalf("expected empty lock table, got %+v", snap)
		}
	}
	mustDebugCheck(t, m)
}

type lockResult struct {
	txn *lockmgr.Txn
	err error
}

func asyncLock(ctx context.Context, txn *lockmgr.Txn, key string, mode lockmgr.Mode) <-chan lockResult {
	ch := make(chan lockResult, 1)
	go func() {
		ch <- lockResult{txn: txn, err: txn.Lock(ctx, key, mode)}
	}()
	return ch
}

func waitLockOK(t *testing.T, ch <-chan lockResult, what string) *lockmgr.Txn {
	t.Helper()
	select {
	case res := <-ch:
		if res.err != nil {
			t.Fatalf("%s: expected lock success, got %v", what, res.err)
		}
		return res.txn
	case <-time.After(testWatchdog):
		t.Fatalf("%s: timed out waiting for lock grant", what)
		return nil
	}
}

func waitLockAbort(t *testing.T, ch <-chan lockResult, reason lockmgr.AbortReason, what string) error {
	t.Helper()
	select {
	case res := <-ch:
		if !errors.Is(res.err, lockmgr.ErrAborted) {
			t.Fatalf("%s: expected error wrapping ErrAborted, got %v", what, res.err)
		}
		var abortErr *lockmgr.AbortError
		if errors.As(res.err, &abortErr) {
			if reason != lockmgr.AbortNone && abortErr.Reason != reason {
				t.Fatalf("%s: expected abort reason %s, got %s (%v)", what, reason, abortErr.Reason, res.err)
			}
		} else if reason != lockmgr.AbortNone {
			t.Fatalf("%s: expected *AbortError with reason %s, got %T", what, reason, res.err)
		}
		return res.err
	case <-time.After(testWatchdog):
		t.Fatalf("%s: timed out waiting for abort", what)
		return nil
	}
}

func assertChannelBlocked(t *testing.T, ch <-chan lockResult, what string) {
	t.Helper()
	select {
	case res := <-ch:
		t.Fatalf("%s: expected call to block, but it returned: %v", what, res.err)
	case <-time.After(50 * time.Millisecond):
	}
}

func TestSharedLocksCoexistAndYoungerDiesInWaitDie(t *testing.T) {
	mgr := lockmgr.NewManager(lockmgr.WaitDie)
	ctx, cancel := testContext(t)
	defer cancel()

	old1 := mgr.Begin()
	old2 := mgr.Begin()
	young := mgr.Begin()

	if err := old1.LockShared(ctx, "k"); err != nil {
		t.Fatalf("old1 S: %v", err)
	}
	if err := old2.LockShared(ctx, "k"); err != nil {
		t.Fatalf("old2 S: %v", err)
	}
	snap := snapshotKey(t, mgr, "k")
	if len(snap.Holders) != 2 || snap.Holders[0].Mode != lockmgr.Shared || snap.Holders[1].Mode != lockmgr.Shared {
		t.Fatalf("expected two S holders, got %+v", snap.Holders)
	}

	// Youngest X requester conflicts with older S holders -> immediate Die.
	err := young.LockExclusive(ctx, "k")
	if !errors.Is(err, lockmgr.ErrAborted) {
		t.Fatalf("expected ErrAborted, got %v", err)
	}
	if reason := abortReasonOf(err); reason != lockmgr.AbortDie {
		t.Fatalf("expected AbortDie, got %s", reason)
	}
	if young.State() != lockmgr.StateAborted {
		t.Fatalf("young tx state = %s, want aborted", young.State())
	}
	if snap := snapshotKey(t, mgr, "k"); len(snap.Waiters) != 0 || len(snap.Holders) != 2 {
		t.Fatalf("die must leave no wait entry and keep holders: %+v", snap)
	}
	mustDebugCheck(t, mgr)

	if err := old1.Commit(); err != nil {
		t.Fatal(err)
	}
	if err := old2.Commit(); err != nil {
		t.Fatal(err)
	}
	assertEmpty(t, mgr)
}

func abortReasonOf(err error) lockmgr.AbortReason {
	var abortErr *lockmgr.AbortError
	if errors.As(err, &abortErr) {
		return abortErr.Reason
	}
	return lockmgr.AbortNone
}

func TestWoundWaitYoungerWaitsAndWakesOnCommit(t *testing.T) {
	mgr := lockmgr.NewManager(lockmgr.WoundWait)
	ctx, cancel := testContext(t)
	defer cancel()

	old := mgr.Begin()
	young := mgr.Begin()
	if err := old.LockExclusive(ctx, "k"); err != nil {
		t.Fatal(err)
	}

	ch := asyncLock(ctx, young, "k", lockmgr.Shared)
	waitUntil(t, time.Second, func() bool {
		return len(snapshotKey(t, mgr, "k").Waiters) == 1
	})
	assertChannelBlocked(t, ch, "young S behind old X")

	if err := old.Commit(); err != nil {
		t.Fatal(err)
	}
	waitLockOK(t, ch, "young S after old commit")
	if young.State() != lockmgr.StateActive {
		t.Fatalf("young state = %s", young.State())
	}
	if err := young.Commit(); err != nil {
		t.Fatal(err)
	}
	assertEmpty(t, mgr)
}

func TestReentrantLockAndSoleUpgrade(t *testing.T) {
	mgr := lockmgr.NewManager(lockmgr.WaitDie)
	ctx, cancel := testContext(t)
	defer cancel()

	txn := mgr.Begin()
	if err := txn.LockShared(ctx, "k"); err != nil {
		t.Fatal(err)
	}
	if err := txn.LockShared(ctx, "k"); err != nil {
		t.Fatalf("reentrant S should be a no-op: %v", err)
	}
	if err := txn.LockExclusive(ctx, "k"); err != nil {
		t.Fatalf("sole S->X upgrade should succeed: %v", err)
	}
	// Re-entrant X acquisition is also a no-op.
	if err := txn.LockExclusive(ctx, "k"); err != nil {
		t.Fatalf("reentrant X should be a no-op: %v", err)
	}
	snap := snapshotKey(t, mgr, "k")
	if len(snap.Holders) != 1 || snap.Holders[0].Mode != lockmgr.Exclusive || !snap.Holders[0].Upgraded {
		t.Fatalf("expected one upgraded X holder, got %+v", snap.Holders)
	}
	if err := txn.Commit(); err != nil {
		t.Fatal(err)
	}
	assertEmpty(t, mgr)
}

func TestUpgradeWaitsForYoungerHolderThenGranted(t *testing.T) {
	mgr := lockmgr.NewManager(lockmgr.WaitDie)
	ctx, cancel := testContext(t)
	defer cancel()

	upgrader := mgr.Begin() // older timestamp
	holder := mgr.Begin()   // younger timestamp
	if err := upgrader.LockShared(ctx, "k"); err != nil {
		t.Fatal(err)
	}
	if err := holder.LockShared(ctx, "k"); err != nil {
		t.Fatal(err)
	}

	upCh := asyncLock(ctx, upgrader, "k", lockmgr.Exclusive)
	waitUntil(t, time.Second, func() bool {
		waiters := snapshotKey(t, mgr, "k").Waiters
		return len(waiters) == 1 && waiters[0].Upgrade && waiters[0].TxnID == upgrader.ID()
	})
	assertChannelBlocked(t, upCh, "older upgrade waiting for younger S holder")

	if err := holder.Commit(); err != nil {
		t.Fatal(err)
	}
	waitLockOK(t, upCh, "upgrade after younger S commits")

	snap := snapshotKey(t, mgr, "k")
	if len(snap.Holders) != 1 || snap.Holders[0].Mode != lockmgr.Exclusive {
		t.Fatalf("upgrader should hold X, got %+v", snap.Holders)
	}
	if err := upgrader.Commit(); err != nil {
		t.Fatal(err)
	}
	assertEmpty(t, mgr)
}

func TestUpgradeHasPriorityOverNewExclusive(t *testing.T) {
	mgr := lockmgr.NewManager(lockmgr.WoundWait)
	ctx, cancel := testContext(t)
	defer cancel()

	old := mgr.Begin()  // ts 1: holds S
	up := mgr.Begin()   // ts 2: holds S, upgrades
	newX := mgr.Begin() // ts 3: new X request

	if err := old.LockShared(ctx, "k"); err != nil {
		t.Fatal(err)
	}
	if err := up.LockShared(ctx, "k"); err != nil {
		t.Fatal(err)
	}

	upCh := asyncLock(ctx, up, "k", lockmgr.Exclusive)
	waitUntil(t, time.Second, func() bool {
		waiters := snapshotKey(t, mgr, "k").Waiters
		return len(waiters) == 1 && waiters[0].Upgrade && waiters[0].TxnID == up.ID()
	})

	newCh := asyncLock(ctx, newX, "k", lockmgr.Exclusive)
	waitUntil(t, time.Second, func() bool {
		return len(snapshotKey(t, mgr, "k").Waiters) == 2
	})

	snap := snapshotKey(t, mgr, "k")
	if snap.Waiters[0].TxnID != up.ID() || !snap.Waiters[0].Upgrade {
		t.Fatalf("upgrade must be queue head, got %+v", snap.Waiters[0])
	}
	if snap.Waiters[1].TxnID != newX.ID() {
		t.Fatalf("new X must queue behind upgrade, got %+v", snap.Waiters[1])
	}
	assertChannelBlocked(t, upCh, "upgrade before old S releases")
	assertChannelBlocked(t, newCh, "new X before upgrade resolves")
	mustDebugCheck(t, mgr)

	// Releasing the oldest S holder lets the head upgrade convert to X.
	if err := old.Commit(); err != nil {
		t.Fatal(err)
	}
	waitLockOK(t, upCh, "upgrade priority grant")

	// The new X must NOT be granted while the upgraded transaction holds X.
	assertChannelBlocked(t, newCh, "new X behind upgraded X holder")
	snap = snapshotKey(t, mgr, "k")
	if len(snap.Holders) != 1 || snap.Holders[0].TxnID != up.ID() || snap.Holders[0].Mode != lockmgr.Exclusive {
		t.Fatalf("expected upgrader X holder, got %+v", snap.Holders)
	}

	if err := up.Commit(); err != nil {
		t.Fatal(err)
	}
	waitLockOK(t, newCh, "queued new X after upgrade commits")
	if err := newX.Commit(); err != nil {
		t.Fatal(err)
	}
	assertEmpty(t, mgr)
}

func TestWaitDieDiePreservesTimestampForRetry(t *testing.T) {
	mgr := lockmgr.NewManager(lockmgr.WaitDie)
	ctx, cancel := testContext(t)
	defer cancel()

	old := mgr.Begin()
	young := mgr.Begin()
	if err := old.LockExclusive(ctx, "k"); err != nil {
		t.Fatal(err)
	}

	originalTS := young.Timestamp()
	err := young.LockExclusive(ctx, "k")
	if reason := abortReasonOf(err); reason != lockmgr.AbortDie {
		t.Fatalf("expected AbortDie, got %s (%v)", reason, err)
	}
	if young.Timestamp() != originalTS {
		t.Fatalf("timestamp changed on abort: %d -> %d", originalTS, young.Timestamp())
	}

	if err := old.Commit(); err != nil {
		t.Fatal(err)
	}
	if err := young.Restart(); err != nil {
		t.Fatalf("Restart: %v", err)
	}
	if young.Attempts() != 1 || young.Timestamp() != originalTS {
		t.Fatalf("retry must keep timestamp %d and record one attempt, got ts=%d attempts=%d",
			originalTS, young.Timestamp(), young.Attempts())
	}
	if err := young.LockExclusive(ctx, "k"); err != nil {
		t.Fatalf("retry after old commit should succeed: %v", err)
	}

	// The retried transaction keeps its old timestamp and is now older than
	// every newly started transaction, so a newer X requester dies against it.
	newer := mgr.Begin()
	newerCh := asyncLock(ctx, newer, "k", lockmgr.Exclusive)
	waitLockAbort(t, newerCh, lockmgr.AbortDie, "newer tx against retried old-timestamp tx")

	if err := young.Commit(); err != nil {
		t.Fatal(err)
	}
	assertEmpty(t, mgr)
}

func TestWoundWaitStripsHeldLocksAndWaitingEntry(t *testing.T) {
	mgr := lockmgr.NewManager(lockmgr.WoundWait)
	ctx, cancel := testContext(t)
	defer cancel()

	old := mgr.Begin()   // ts 1: wounds the young transaction
	young := mgr.Begin() // ts 2: holds X(K), waits for S(L)

	if err := old.LockExclusive(ctx, "L"); err != nil {
		t.Fatal(err)
	}
	if err := young.LockExclusive(ctx, "K"); err != nil {
		t.Fatal(err)
	}

	youngWaitCh := asyncLock(ctx, young, "L", lockmgr.Shared)
	waitUntil(t, time.Second, func() bool {
		waiters := snapshotKey(t, mgr, "L").Waiters
		return len(waiters) == 1 && waiters[0].TxnID == young.ID()
	})
	assertChannelBlocked(t, youngWaitCh, "young waiting on L")

	// Oldest transaction requests X(K), conflict with young's X(K): wound.
	if err := old.LockExclusive(ctx, "K"); err != nil {
		t.Fatalf("older wounder request should be granted after preemption: %v", err)
	}
	waitLockAbort(t, youngWaitCh, lockmgr.AbortWound, "wounded young waiting on L")

	if young.State() != lockmgr.StateAborted || young.AbortReason() != lockmgr.AbortWound {
		t.Fatalf("young must be aborted as wounded, state=%s reason=%s", young.State(), young.AbortReason())
	}

	snapK := snapshotKey(t, mgr, "K")
	if len(snapK.Holders) != 1 || snapK.Holders[0].TxnID != old.ID() || snapK.Holders[0].Mode != lockmgr.Exclusive {
		t.Fatalf("K should be owned solely by old X, got %+v", snapK)
	}
	if len(snapK.Waiters) != 0 {
		t.Fatalf("K queue must be empty after wound cleanup: %+v", snapK.Waiters)
	}
	snapL := snapshotKey(t, mgr, "L")
	if len(snapL.Holders) != 1 || snapL.Holders[0].TxnID != old.ID() {
		t.Fatalf("L should retain old X holder, got %+v", snapL)
	}
	if len(snapL.Waiters) != 0 {
		t.Fatalf("L waiting entry of wounded tx must be removed: %+v", snapL.Waiters)
	}
	mustDebugCheck(t, mgr)

	if err := old.Commit(); err != nil {
		t.Fatal(err)
	}
	assertEmpty(t, mgr)
}

func TestWoundWaitWakesCompatibleQueueAfterPreemption(t *testing.T) {
	mgr := lockmgr.NewManager(lockmgr.WoundWait)
	ctx, cancel := testContext(t)
	defer cancel()

	old := mgr.Begin()    // ts 1: S(K) requester, wounds X holder
	young := mgr.Begin()  // ts 2: holds X(K)
	queued := mgr.Begin() // ts 3: queued S(K) waiter

	if err := young.LockExclusive(ctx, "K"); err != nil {
		t.Fatal(err)
	}
	queuedCh := asyncLock(ctx, queued, "K", lockmgr.Shared)
	waitUntil(t, time.Second, func() bool {
		return len(snapshotKey(t, mgr, "K").Waiters) == 1
	})
	assertChannelBlocked(t, queuedCh, "queued S behind young X")

	if err := old.LockShared(ctx, "K"); err != nil {
		t.Fatalf("older S request should succeed after wound: %v", err)
	}
	waitLockOK(t, queuedCh, "compatible queued S must be woken by wound cleanup")

	if young.State() != lockmgr.StateAborted || young.AbortReason() != lockmgr.AbortWound {
		t.Fatalf("young X holder should be wounded: state=%s reason=%s", young.State(), young.AbortReason())
	}
	if queued.State() != lockmgr.StateActive {
		t.Fatalf("queued S waiter should remain active and granted, state=%s", queued.State())
	}

	snap := snapshotKey(t, mgr, "K")
	if len(snap.Waiters) != 0 {
		t.Fatalf("queue should be drained, got %+v", snap.Waiters)
	}
	if len(snap.Holders) != 2 {
		t.Fatalf("expected two compatible S holders (queued + wounder), got %+v", snap.Holders)
	}
	if snap.Holders[0].Mode != lockmgr.Shared || snap.Holders[1].Mode != lockmgr.Shared {
		t.Fatalf("all holders must be S, got %+v", snap.Holders)
	}
	holderTxns := map[uint64]bool{snap.Holders[0].TxnID: true, snap.Holders[1].TxnID: true}
	if !holderTxns[old.ID()] || !holderTxns[queued.ID()] {
		t.Fatalf("unexpected holder set: %+v", snap.Holders)
	}
	mustDebugCheck(t, mgr)

	if err := queued.Commit(); err != nil {
		t.Fatal(err)
	}
	if err := old.Commit(); err != nil {
		t.Fatal(err)
	}
	assertEmpty(t, mgr)
}

func TestContextCancellationWithdrawsQueuedRequest(t *testing.T) {
	mgr := lockmgr.NewManager(lockmgr.WoundWait)
	ctx, cancel := testContext(t)
	defer cancel()

	holder := mgr.Begin()
	if err := holder.LockExclusive(ctx, "k"); err != nil {
		t.Fatal(err)
	}

	waitCtx, cancelWait := context.WithCancel(context.Background())
	waiting := mgr.Begin()
	ch := asyncLock(waitCtx, waiting, "k", lockmgr.Shared)
	waitUntil(t, time.Second, func() bool {
		return len(snapshotKey(t, mgr, "k").Waiters) == 1
	})

	cancelWait()
	select {
	case res := <-ch:
		if !errors.Is(res.err, context.Canceled) {
			t.Fatalf("expected context.Canceled, got %v", res.err)
		}
	case <-time.After(testWatchdog):
		t.Fatal("cancelled Lock did not return")
	}

	snap := snapshotKey(t, mgr, "k")
	if len(snap.Waiters) != 0 || len(snap.Holders) != 1 {
		t.Fatalf("cancelled request must be removed and holder retained: %+v", snap)
	}
	if waiting.State() != lockmgr.StateActive {
		t.Fatalf("cancelling a wait must not abort the transaction: %s", waiting.State())
	}
	mustDebugCheck(t, mgr)

	if err := holder.Commit(); err != nil {
		t.Fatal(err)
	}
	if err := waiting.Commit(); err != nil {
		t.Fatal(err)
	}
	assertEmpty(t, mgr)
}

func TestWakeupBatchSharedAndChainedExclusive(t *testing.T) {
	t.Run("batch consecutive S after X release (Wait-Die old waiters)", func(t *testing.T) {
		mgr := lockmgr.NewManager(lockmgr.WaitDie)
		ctx, cancel := testContext(t)
		defer cancel()

		const n = 8
		oldWaiters := make([]*lockmgr.Txn, n)
		for i := range oldWaiters {
			oldWaiters[i] = mgr.Begin() // timestamps 1..n, all older than the X holder
		}
		xHolder := mgr.Begin() // timestamp n+1, youngest
		if err := xHolder.LockExclusive(ctx, "k"); err != nil {
			t.Fatal(err)
		}

		results := make(chan lockResult, n)
		for _, txn := range oldWaiters {
			go func(tx *lockmgr.Txn) { results <- lockResult{txn: tx, err: tx.LockShared(ctx, "k")} }(txn)
		}
		waitUntil(t, time.Second, func() bool {
			return len(snapshotKey(t, mgr, "k").Waiters) == n
		})

		if err := xHolder.Commit(); err != nil {
			t.Fatal(err)
		}
		for i := 0; i < n; i++ {
			res := <-results
			if res.err != nil {
				t.Fatalf("batch S waiter %d failed: %v", i, res.err)
			}
		}
		snap := snapshotKey(t, mgr, "k")
		if len(snap.Holders) != n {
			t.Fatalf("expected %d S holders woken together, got %d", n, len(snap.Holders))
		}
		for _, h := range snap.Holders {
			if h.Mode != lockmgr.Shared {
				t.Fatalf("batch wake produced non-S holder: %+v", h)
			}
		}
		mustDebugCheck(t, mgr)
		for _, txn := range oldWaiters {
			if err := txn.Commit(); err != nil {
				t.Fatal(err)
			}
		}
		assertEmpty(t, mgr)
	})

	t.Run("single X handoff chain (Wound-Wait)", func(t *testing.T) {
		mgr := lockmgr.NewManager(lockmgr.WoundWait)
		ctx, cancel := testContext(t)
		defer cancel()

		first := mgr.Begin()
		if err := first.LockShared(ctx, "x"); err != nil {
			t.Fatal(err)
		}

		const n = 5
		chain := make(chan lockResult, n)
		for i := 0; i < n; i++ {
			txn := mgr.Begin()
			go func(tx *lockmgr.Txn) {
				chain <- lockResult{txn: tx, err: tx.LockExclusive(ctx, "x")}
			}(txn)
			// Force FIFO enqueue order to match timestamp order so each X
			// handoff has the oldest remaining waiter at the frontier.
			wantDepth := i + 1
			waitUntil(t, time.Second, func() bool {
				return len(snapshotKey(t, mgr, "x").Waiters) == wantDepth
			})
		}

		if err := first.Commit(); err != nil {
			t.Fatal(err)
		}
		// Each X is granted alone; committing it hands the key to the next
		// queued X. Every handoff must wake exactly one waiter.
		for i := 0; i < n; i++ {
			select {
			case res := <-chain:
				if res.err != nil {
					t.Fatalf("chained X waiter %d failed: %v", i, res.err)
				}
				snap := snapshotKey(t, mgr, "x")
				if len(snap.Holders) != 1 || snap.Holders[0].Mode != lockmgr.Exclusive || snap.Holders[0].TxnID != res.txn.ID() {
					t.Fatalf("step %d: expected exactly the granted X holder, got %+v", i, snap.Holders)
				}
				if err := res.txn.Commit(); err != nil {
					t.Fatalf("commit chained holder %d: %v", i, err)
				}
			case <-time.After(testWatchdog):
				t.Fatalf("chained X handoff %d did not wake (lost wakeup?)", i)
			}
		}
		assertEmpty(t, mgr)
	})
}

func TestConcurrentUpgradeConflictBothPolicies(t *testing.T) {
	for _, policy := range []lockmgr.Policy{lockmgr.WaitDie, lockmgr.WoundWait} {
		policy := policy
		t.Run(policy.String(), func(t *testing.T) {
			const iterations = 64
			for iter := 0; iter < iterations; iter++ {
				mgr := lockmgr.NewManager(policy)
				ctx, cancel := testContext(t)

				t1 := mgr.Begin()
				t2 := mgr.Begin()
				if err := t1.LockShared(ctx, "k"); err != nil {
					cancel()
					t.Fatalf("iter %d t1 S: %v", iter, err)
				}
				if err := t2.LockShared(ctx, "k"); err != nil {
					cancel()
					t.Fatalf("iter %d t2 S: %v", iter, err)
				}

				start := make(chan struct{})
				ready := make(chan struct{}, 2)
				results := make(chan lockResult, 2)
				go func(tx *lockmgr.Txn) {
					ready <- struct{}{}
					<-start
					results <- lockResult{txn: tx, err: tx.Upgrade(ctx, "k")}
				}(t1)
				go func(tx *lockmgr.Txn) {
					ready <- struct{}{}
					<-start
					results <- lockResult{txn: tx, err: tx.Upgrade(ctx, "k")}
				}(t2)
				<-ready
				<-ready
				close(start)

				var winners, losers []lockResult
				for i := 0; i < 2; i++ {
					select {
					case res := <-results:
						if res.err == nil {
							winners = append(winners, res)
						} else {
							losers = append(losers, res)
						}
					case <-time.After(testWatchdog):
						cancel()
						t.Fatalf("iter %d (%s): concurrent upgrade did not finish", iter, policy)
					}
				}

				if len(winners) != 1 || len(losers) != 1 {
					cancel()
					t.Fatalf("iter %d (%s): want exactly 1 granted upgrade and 1 abort, got %d wins %d losses",
						iter, policy, len(winners), len(losers))
				}
				winner := winners[0].txn
				loser := losers[0].txn
				wantReason := lockmgr.AbortDie
				if policy == lockmgr.WoundWait {
					wantReason = lockmgr.AbortWound
				}
				if reason := abortReasonOf(losers[0].err); reason != wantReason {
					cancel()
					t.Fatalf("iter %d (%s): loser reason = %s, want %s (err=%v)",
						iter, policy, reason, wantReason, losers[0].err)
				}
				if loser.State() != lockmgr.StateAborted {
					cancel()
					t.Fatalf("iter %d: loser state = %s", iter, loser.State())
				}
				loserTS := loser.Timestamp()
				if err := winner.Commit(); err != nil {
					cancel()
					t.Fatalf("iter %d: winner commit: %v", iter, err)
				}
				assertEmpty(t, mgr)

				// The aborted upgrader retries with its original timestamp and
				// eventually takes the key.
				if err := loser.Restart(); err != nil {
					cancel()
					t.Fatalf("iter %d: loser restart: %v", iter, err)
				}
				if loser.Timestamp() != loserTS || loser.Attempts() != 1 {
					cancel()
					t.Fatalf("iter %d: retry lost timestamp/attempt: ts=%d want %d attempts=%d",
						iter, loser.Timestamp(), loserTS, loser.Attempts())
				}
				if err := loser.LockExclusive(ctx, "k"); err != nil {
					cancel()
					t.Fatalf("iter %d: retried loser lock: %v", iter, err)
				}
				if err := loser.Commit(); err != nil {
					cancel()
					t.Fatalf("iter %d: retried loser commit: %v", iter, err)
				}
				assertEmpty(t, mgr)
				cancel()
			}
		})
	}
}

// TestWaitDieReevaluatesQueuedWaiterAfterUpgrade is a regression test for
// the cycle found by the stress dump: an old transaction holds S and waits
// on an S->X upgrade blocked by a younger S holder; a youngest S requester
// queues behind the upgrade (head-of-line, compatible with current S
// holders). When the younger S holder releases and the upgrade converts to
// X, the queued young S waiter must be re-evaluated against the new older
// (upgraded) holder chain and die instead of waiting forever.
func TestWaitDieReevaluatesQueuedWaiterAfterUpgrade(t *testing.T) {
	mgr := lockmgr.NewManager(lockmgr.WaitDie)
	ctx, cancel := testContext(t)
	defer cancel()

	// Timestamp order is chosen so the tail S waiter survives the
	// transitive FIFO-frontier check at enqueue (it is older than the
	// frontier's S blocker) but is younger than the upgrader whose base
	// converts S -> X, so the post-upgrade direct conflict kills it.
	upgrader := mgr.Begin() // ts 1: holds S, wants X (becomes old X holder)
	tail := mgr.Begin()     // ts 2: queued S waiter behind the upgrade
	blocker := mgr.Begin()  // ts 3: youngest S holder blocking the upgrade

	if err := upgrader.LockShared(ctx, "k"); err != nil {
		t.Fatal(err)
	}
	if err := blocker.LockShared(ctx, "k"); err != nil {
		t.Fatal(err)
	}

	upCh := asyncLock(ctx, upgrader, "k", lockmgr.Exclusive)
	waitUntil(t, time.Second, func() bool {
		waiters := snapshotKey(t, mgr, "k").Waiters
		return len(waiters) == 1 && waiters[0].Upgrade && waiters[0].TxnID == upgrader.ID()
	})

	tailCh := asyncLock(ctx, tail, "k", lockmgr.Shared)
	waitUntil(t, time.Second, func() bool {
		return len(snapshotKey(t, mgr, "k").Waiters) == 2
	})
	assertChannelBlocked(t, tailCh, "tail S HOL behind pending upgrade")

	// Releasing the younger S holder admits the head upgrade to X; the
	// strengthened scheduler must then die the young queued S waiter.
	if err := blocker.Commit(); err != nil {
		t.Fatal(err)
	}
	waitLockOK(t, upCh, "head upgrade granted after blocker release")
	waitLockAbort(t, tailCh, lockmgr.AbortDie, "tail waiter re-evaluated after upgrade")

	if tail.State() != lockmgr.StateAborted {
		t.Fatalf("tail should be aborted, state=%s", tail.State())
	}
	snap := snapshotKey(t, mgr, "k")
	if len(snap.Holders) != 1 || snap.Holders[0].TxnID != upgrader.ID() || snap.Holders[0].Mode != lockmgr.Exclusive {
		t.Fatalf("only upgraded X holder should remain, got %+v", snap.Holders)
	}
	if len(snap.Waiters) != 0 {
		t.Fatalf("dead tail waiter must be removed from queue: %+v", snap.Waiters)
	}
	mustDebugCheck(t, mgr)

	if err := upgrader.Commit(); err != nil {
		t.Fatal(err)
	}
	assertEmpty(t, mgr)
}

func TestManagerRunRetriesAbortWithSameTimestamp(t *testing.T) {
	mgr := lockmgr.NewManager(lockmgr.WaitDie)
	ctx, cancel := testContext(t)
	defer cancel()

	old := mgr.Begin()
	if err := old.LockExclusive(ctx, "k"); err != nil {
		t.Fatal(err)
	}
	go func() {
		time.Sleep(20 * time.Millisecond)
		_ = old.Commit()
	}()

	attempts := 0
	err := mgr.Run(ctx, func(txn *lockmgr.Txn) error {
		attempts++
		return txn.LockExclusive(ctx, "k")
	})
	if err != nil {
		t.Fatalf("Run: %v", err)
	}
	if attempts < 2 {
		t.Fatalf("expected at least one protocol retry, fn ran %d times", attempts)
	}
	assertEmpty(t, mgr)
}
