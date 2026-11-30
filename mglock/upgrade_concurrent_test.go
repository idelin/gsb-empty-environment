package mglock

import (
	"errors"
	"sync"
	"sync/atomic"
	"testing"
	"time"
)

// TestConcurrentDualUpgradeNoDeadlock hammers the exact scenario that
// deadlocks naive lock managers: many transactions holding compatible S
// locks concurrently request an S->X upgrade on the same resource. Under
// Wound-Wait the timestamp ordering guarantees exactly one upgrader wins and
// every loser is wounded, so all goroutines must finish without hanging and
// the resource must end with no residual locks.
func TestConcurrentDualUpgradeNoDeadlock(t *testing.T) {
	mgr := NewManager()
	db := Resource{Level: Database, Name: "db"}

	const n = 40
	var wg sync.WaitGroup
	var wounds, winners int64
	start := make(chan struct{})

	for i := 0; i < n; i++ {
		wg.Add(1)
		go func() {
			defer wg.Done()
			txn := mgr.Begin()
			if err := mgr.Acquire(txn, db, S); err != nil {
				t.Errorf("initial S: %v", err)
				return
			}
			<-start // maximize the chance of simultaneous upgrades
			err := mgr.Upgrade(txn, db, X)
			switch {
			case err == nil:
				// The upgrade was granted, but the transaction can still be
				// wounded by an older upgrader in the window before Commit.
				if cerr := mgr.Commit(txn); cerr != nil {
					if !errors.Is(cerr, ErrTxnWounded) {
						t.Errorf("winner commit: %v", cerr)
						return
					}
					atomic.AddInt64(&wounds, 1)
					if rerr := mgr.Rollback(txn); rerr != nil {
						t.Errorf("post-grant rollback: %v", rerr)
					}
					return
				}
				atomic.AddInt64(&winners, 1)
			case errors.Is(err, ErrTxnWounded):
				atomic.AddInt64(&wounds, 1)
				if rerr := mgr.Rollback(txn); rerr != nil {
					t.Errorf("loser rollback: %v", rerr)
				}
			default:
				t.Errorf("unexpected upgrade error: %v", err)
			}
		}()
	}

	close(start)
	done := make(chan struct{})
	go func() { wg.Wait(); close(done) }()
	select {
	case <-done:
	case <-time.After(15 * time.Second):
		t.Fatal("deadlock: concurrent S->X upgrades did not converge")
	}

	if winners < 1 {
		t.Fatal("at least one upgrade must win")
	}
	if winners+wounds != n {
		t.Fatalf("every upgrader must either win or be wounded: winners=%d wounds=%d total=%d",
			winners, wounds, n)
	}
	// At no instant may two exclusive upgrades be granted together; the
	// snapshot-based invariant checker in the stress test covers that, and
	// here we additionally assert the resource is fully drained afterwards.
	snap := mgr.Snapshot()
	for _, rs := range snap.Resources {
		if len(rs.Holders) != 0 || len(rs.Waiters) != 0 {
			t.Fatalf("resource %s not clean: holders=%v waiters=%v",
				rs.Res.Name, rs.Holders, rs.Waiters)
		}
	}
}

// TestWoundReleasesAllHierarchyLevels verifies that wounding a transaction
// atomically reclaims locks at every hierarchy level, not just the one where
// the conflict occurred, and cascades wakeups to queued successors.
func TestWoundReleasesAllHierarchyLevels(t *testing.T) {
	mgr := NewManager()
	db := Resource{Level: Database, Name: "db"}
	tbl := Resource{Level: Table, Name: "db/t", Parent: "db"}
	page := Resource{Level: Page, Name: "db/t/p", Parent: "db/t"}
	row := Resource{Level: Row, Name: "db/t/p/r", Parent: "db/t/p"}

	// Create the older requester first so its timestamp is the smaller one;
	// the victim that acquires locks later is the younger transaction.
	older := mgr.Begin()
	victim := mgr.Begin()
	mustAcquire(t, mgr, victim, db, IX)
	mustAcquire(t, mgr, victim, tbl, IX)
	mustAcquire(t, mgr, victim, page, IX)
	mustAcquire(t, mgr, victim, row, X)

	// An older requester conflicts with the victim's database-level IX by
	// requesting SIX; this wounds the victim and must reclaim its whole chain.
	got := make(chan error, 1)
	go func() { got <- mgr.Acquire(older, db, SIX) }()

	select {
	case err := <-got:
		if err != nil {
			t.Fatalf("older db SIX: %v", err)
		}
	case <-time.After(3 * time.Second):
		t.Fatal("older requester blocked: victim not wounded")
	}

	if victim.State() != Wounded {
		t.Fatalf("victim state=%s want WOUNDED", victim.State())
	}
	for _, res := range []Resource{db, tbl, page, row} {
		if _, ok := victim.HeldMode(res.Name); ok {
			t.Fatalf("wounded victim still holds %s", res.Name)
		}
	}

	// Every level must now be grantable to a fresh transaction without
	// blocking, proving full release and cascaded wakeups work.
	if err := mgr.Rollback(older); err != nil {
		t.Fatal(err)
	}
	next := mgr.Begin()
	mustAcquire(t, mgr, next, db, X)
	if err := mgr.Rollback(next); err != nil {
		t.Fatal(err)
	}
	if err := mgr.Rollback(victim); err != nil {
		t.Fatal(err)
	}
}
