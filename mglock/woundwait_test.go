package mglock

import (
	"errors"
	"testing"
	"time"
)

func newSingleResource(t *testing.T) (*Manager, *Transaction, Resource, *Transaction) {
	t.Helper()
	mgr := NewManager()
	db := Resource{Level: Database, Name: "db"}
	old := mgr.Begin()
	young := mgr.Begin()
	if old.TS() >= young.TS() {
		t.Fatalf("timestamps not monotonic: %d >= %d", old.TS(), young.TS())
	}
	return mgr, old, db, young
}

func TestWoundWait_OlderWoundsYoungerHolder(t *testing.T) {
	mgr, old, db, young := newSingleResource(t)

	mustAcquire(t, mgr, young, db, X)

	wounded := make(chan error, 1)
	go func() {
		// Older transaction wants the conflicting lock: it must wound the
		// younger holder and get the lock promptly.
		wounded <- mgr.Acquire(old, db, X)
	}()

	select {
	case err := <-wounded:
		if err != nil {
			t.Fatalf("older acquire: %v", err)
		}
	case <-time.After(2 * time.Second):
		t.Fatal("older transaction starved: younger holder not wounded")
	}

	if young.State() != Wounded {
		t.Fatalf("younger state=%s want WOUNDED", young.State())
	}
	if _, ok := young.HeldMode(db.Name); ok {
		t.Fatal("wounded transaction still holds its lock")
	}
	if err := mgr.Acquire(young, db, S); !errors.Is(err, ErrTxnWounded) {
		t.Fatalf("wounded acquire: got %v want ErrTxnWounded", err)
	}
	if err := mgr.Commit(young); !errors.Is(err, ErrTxnWounded) {
		t.Fatalf("wounded commit: got %v want ErrTxnWounded", err)
	}
	if err := mgr.Rollback(young); err != nil {
		t.Fatalf("wounded rollback: %v", err)
	}
	if err := mgr.Commit(old); err != nil {
		t.Fatal(err)
	}
}

func TestWoundWait_YoungerWaitsForOlder(t *testing.T) {
	mgr, old, db, young := newSingleResource(t)

	mustAcquire(t, mgr, old, db, X)

	got := make(chan error, 1)
	go func() { got <- mgr.Acquire(young, db, X) }()

	select {
	case err := <-got:
		t.Fatalf("younger acquired through older holder: %v", err)
	case <-time.After(50 * time.Millisecond):
	}
	if old.State() != Active {
		t.Fatalf("older holder state=%s, must never be wounded by a younger txn", old.State())
	}

	if err := mgr.Rollback(old); err != nil {
		t.Fatal(err)
	}
	select {
	case err := <-got:
		if err != nil {
			t.Fatalf("younger acquire after release: %v", err)
		}
	case <-time.After(2 * time.Second):
		t.Fatal("younger transaction not woken after older holder released")
	}
	if err := mgr.Rollback(young); err != nil {
		t.Fatal(err)
	}
}

func TestWoundWait_WaitingTransactionGetsWounded(t *testing.T) {
	mgr := NewManager()
	db := Resource{Level: Database, Name: "db"}

	// Timestamp order: holder(1) < waiter(2) < requester(3). The waiter is
	// queued behind the holder; the new requester is younger and cannot
	// wound anyone. Instead wound the waiter directly through a conflict on
	// a second resource it holds, proving queued requests fail fast.
	holder := mgr.Begin()
	older := mgr.Begin() // older than the waiter created next
	waiter := mgr.Begin()
	mustAcquire(t, mgr, holder, db, X)
	db2 := Resource{Level: Database, Name: "db2"}
	mustAcquire(t, mgr, waiter, db2, X)

	waitErr := make(chan error, 1)
	go func() { waitErr <- mgr.Acquire(waiter, db, X) }()
	time.Sleep(30 * time.Millisecond)

	// An older transaction conflicts on db2 (held by the parked waiter)
	// and wounds it, which must also fail its queued request on db.
	go func() { _ = mgr.Acquire(older, db2, X) }()

	select {
	case err := <-waitErr:
		if !errors.Is(err, ErrTxnWounded) {
			t.Fatalf("queued request after wound: got %v want ErrTxnWounded", err)
		}
	case <-time.After(2 * time.Second):
		t.Fatal("wounded waiting transaction was not notified")
	}
	if waiter.State() != Wounded {
		t.Fatalf("waiter state=%s want WOUNDED", waiter.State())
	}
	if _, ok := waiter.HeldMode(db2.Name); ok {
		t.Fatal("wounded waiter kept its db2 lock")
	}
	if err := mgr.Rollback(waiter); err != nil {
		t.Fatal(err)
	}
	if err := mgr.Rollback(holder); err != nil {
		t.Fatal(err)
	}
	if err := mgr.Rollback(older); err != nil {
		t.Fatal(err)
	}
}

func TestQueueNoBypass(t *testing.T) {
	mgr := NewManager()
	db := Resource{Level: Database, Name: "db"}
	holder := mgr.Begin()
	waiterA := mgr.Begin()
	waiterB := mgr.Begin()
	mustAcquire(t, mgr, holder, db, X)

	errA := make(chan error, 1)
	errB := make(chan error, 1)
	go func() { errA <- mgr.Acquire(waiterA, db, X) }()
	time.Sleep(20 * time.Millisecond)
	go func() { errB <- mgr.Acquire(waiterB, db, X) }()
	time.Sleep(20 * time.Millisecond)

	// Releasing the holder must wake A first; B must stay blocked behind A.
	if err := mgr.Rollback(holder); err != nil {
		t.Fatal(err)
	}
	select {
	case err := <-errA:
		if err != nil {
			t.Fatalf("waiter A: %v", err)
		}
	case <-time.After(2 * time.Second):
		t.Fatal("head waiter not woken")
	}
	select {
	case <-errB:
		t.Fatal("waiter B bypassed the queued head request")
	case <-time.After(50 * time.Millisecond):
	}
	if err := mgr.Rollback(waiterA); err != nil {
		t.Fatal(err)
	}
	select {
	case err := <-errB:
		if err != nil {
			t.Fatalf("waiter B after A release: %v", err)
		}
	case <-time.After(2 * time.Second):
		t.Fatal("waiter B not woken after A release")
	}
	if err := mgr.Rollback(waiterB); err != nil {
		t.Fatal(err)
	}
}

func TestUpgradePriorityAndWoundWait(t *testing.T) {
	mgr := NewManager()
	db := Resource{Level: Database, Name: "db"}
	readerOld := mgr.Begin()
	readerYoung := mgr.Begin()
	mustAcquire(t, mgr, readerOld, db, S)
	mustAcquire(t, mgr, readerYoung, db, S)

	// Both readers upgrade to X. Classic upgrade deadlock is impossible:
	// the older reader wounds the younger shared holder and proceeds.
	upOld := make(chan error, 1)
	upYoung := make(chan error, 1)
	go func() { upOld <- mgr.Upgrade(readerOld, db, X) }()
	time.Sleep(20 * time.Millisecond)
	go func() { upYoung <- mgr.Upgrade(readerYoung, db, X) }()

	select {
	case err := <-upOld:
		if err != nil {
			t.Fatalf("older upgrade: %v", err)
		}
	case <-time.After(2 * time.Second):
		t.Fatal("older upgrade did not wound the younger shared reader")
	}

	if readerYoung.State() != Wounded {
		t.Fatalf("younger reader state=%s want WOUNDED", readerYoung.State())
	}
	select {
	case err := <-upYoung:
		if !errors.Is(err, ErrTxnWounded) {
			t.Fatalf("younger upgrade err=%v want ErrTxnWounded", err)
		}
	case <-time.After(2 * time.Second):
		t.Fatal("wounded younger upgrade not notified")
	}

	if mode, ok := readerOld.HeldMode(db.Name); !ok || mode != X {
		t.Fatalf("older reader mode=(%s,%v) want X", mode, ok)
	}
	if err := mgr.Commit(readerOld); err != nil {
		t.Fatal(err)
	}
	if err := mgr.Rollback(readerYoung); err != nil {
		t.Fatal(err)
	}
}

func TestUpgradeJumpsAheadOfExternalWaiters(t *testing.T) {
	mgr := NewManager()
	db := Resource{Level: Database, Name: "db"}
	secondReader := mgr.Begin() // oldest: its S blocks the upgrade without wounding
	upgrader := mgr.Begin()
	external := mgr.Begin()

	// Two S readers start first; an ordinary external X writer queues, then
	// the older reader requests an S->X upgrade which must jump the queue.
	mustAcquire(t, mgr, upgrader, db, S)
	mustAcquire(t, mgr, secondReader, db, S)

	// An external writer queues an ordinary X request (blocked by the S
	// readers), then the upgrader requests S->X: its upgrade must jump ahead
	// of the external waiter.
	extErr := make(chan error, 1)
	go func() { extErr <- mgr.Acquire(external, db, X) }()
	time.Sleep(20 * time.Millisecond)

	upErr := make(chan error, 1)
	go func() { upErr <- mgr.Upgrade(upgrader, db, X) }()
	time.Sleep(20 * time.Millisecond)

	snap := mgr.Snapshot()
	var rs ResourceSnapshot
	for _, candidate := range snap.Resources {
		if candidate.Res.Name == db.Name {
			rs = candidate
		}
	}
	if len(rs.Waiters) < 2 || !rs.Waiters[0].Upgrade {
		t.Fatalf("upgrade not queued at front: %+v", rs.Waiters)
	}

	// Once the second reader releases, the queued upgrade (older than the
	// external waiter and positioned ahead of it) is granted first.
	if err := mgr.Rollback(secondReader); err != nil {
		t.Fatal(err)
	}
	select {
	case err := <-upErr:
		if err != nil {
			t.Fatalf("upgrade: %v", err)
		}
	case <-time.After(2 * time.Second):
		t.Fatal("upgrade not granted ahead of the external waiter")
	}
	select {
	case <-extErr:
		t.Fatal("external waiter bypassed the pending upgrade")
	case <-time.After(50 * time.Millisecond):
	}
	if mode, _ := upgrader.HeldMode(db.Name); mode != X {
		t.Fatalf("upgrader mode=%s want X", mode)
	}
	if err := mgr.Rollback(upgrader); err != nil {
		t.Fatal(err)
	}
	select {
	case err := <-extErr:
		if err != nil {
			t.Fatalf("external after upgrade release: %v", err)
		}
	case <-time.After(2 * time.Second):
		t.Fatal("external waiter not woken")
	}
	if err := mgr.Rollback(external); err != nil {
		t.Fatal(err)
	}
}

func TestCompositionSPlusIXIsSIX(t *testing.T) {
	mgr := NewManager()
	db := Resource{Level: Database, Name: "db"}
	txn := mgr.Begin()
	mustAcquire(t, mgr, txn, db, S)
	mustAcquire(t, mgr, txn, db, IX)
	mode, ok := txn.HeldMode(db.Name)
	if !ok || mode != SIX {
		t.Fatalf("S + IX -> mode=(%s,%v) want SIX", mode, ok)
	}
	if err := mgr.Commit(txn); err != nil {
		t.Fatal(err)
	}
}
