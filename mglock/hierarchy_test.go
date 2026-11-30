package mglock

import (
	"errors"
	"testing"
)

func buildHierarchy(t *testing.T, mgr *Manager) (Resource, Resource, Resource, Resource) {
	t.Helper()
	db := Resource{Level: Database, Name: "db"}
	tbl := Resource{Level: Table, Name: "db/t1", Parent: "db"}
	page := Resource{Level: Page, Name: "db/t1/p1", Parent: "db/t1"}
	row := Resource{Level: Row, Name: "db/t1/p1/r1", Parent: "db/t1/p1"}
	seed := mgr.Begin()
	for _, res := range []Resource{db, tbl, page, row} {
		if err := mgr.Acquire(seed, res, IS); err != nil {
			t.Fatalf("seed %s: %v", res.Name, err)
		}
	}
	if err := mgr.Rollback(seed); err != nil {
		t.Fatalf("seed rollback: %v", err)
	}
	return db, tbl, page, row
}

func TestHierarchyIntentionRejection(t *testing.T) {
	mgr := NewManager()
	db, tbl, page, row := buildHierarchy(t, mgr)

	txn := mgr.Begin()

	// Row S without any ancestor intention locks is rejected.
	if err := mgr.Acquire(txn, row, S); !errors.Is(err, ErrHierarchy) {
		t.Fatalf("row S without ancestors: got %v want ErrHierarchy", err)
	}

	// Only IS on db/table is not enough for row X: page is missing and
	// IS is too weak anyway.
	if err := mgr.Acquire(txn, db, IS); err != nil {
		t.Fatal(err)
	}
	if err := mgr.Acquire(txn, tbl, IS); err != nil {
		t.Fatal(err)
	}
	if err := mgr.Acquire(txn, page, IS); err != nil {
		t.Fatal(err)
	}
	if err := mgr.Acquire(txn, row, X); !errors.Is(err, ErrHierarchy) {
		t.Fatalf("row X under IS ancestors: got %v want ErrHierarchy", err)
	}

	// Strengthen the full ancestor chain to IX: row X is now legal.
	if err := mgr.Upgrade(txn, db, IX); err != nil {
		t.Fatal(err)
	}
	if err := mgr.Upgrade(txn, tbl, IX); err != nil {
		t.Fatal(err)
	}
	if err := mgr.Upgrade(txn, page, IX); err != nil {
		t.Fatal(err)
	}
	if err := mgr.Acquire(txn, row, X); err != nil {
		t.Fatalf("row X under IX ancestors: %v", err)
	}

	// SIX ancestors satisfy IX intention requirements as well.
	other := mgr.Begin()
	db2 := Resource{Level: Database, Name: "db2"}
	tbl2 := Resource{Level: Table, Name: "db2/t", Parent: "db2"}
	page2 := Resource{Level: Page, Name: "db2/t/p", Parent: "db2/t"}
	row2 := Resource{Level: Row, Name: "db2/t/p/r", Parent: "db2/t/p"}
	mustAcquire(t, mgr, other, db2, SIX)
	mustAcquire(t, mgr, other, tbl2, SIX)
	mustAcquire(t, mgr, other, page2, SIX)
	if err := mgr.Acquire(other, row2, X); err != nil {
		t.Fatalf("row X under SIX ancestors: %v", err)
	}

	if err := mgr.Rollback(txn); err != nil {
		t.Fatal(err)
	}
	if err := mgr.Rollback(other); err != nil {
		t.Fatal(err)
	}
}

func TestBottomUpRelease(t *testing.T) {
	mgr := NewManager()
	db, tbl, page, row := buildHierarchy(t, mgr)

	txn := mgr.Begin()
	mustAcquire(t, mgr, txn, db, IX)
	mustAcquire(t, mgr, txn, tbl, IX)
	mustAcquire(t, mgr, txn, page, IX)
	mustAcquire(t, mgr, txn, row, X)

	// Releasing ancestors while a descendant row lock remains is forbidden.
	if err := mgr.Release(txn, page); !errors.Is(err, ErrDescendantLocks) {
		t.Fatalf("release page with row lock: got %v want ErrDescendantLocks", err)
	}
	if err := mgr.Release(txn, tbl); !errors.Is(err, ErrDescendantLocks) {
		t.Fatalf("release table with row lock: got %v want ErrDescendantLocks", err)
	}
	if err := mgr.Release(txn, db); !errors.Is(err, ErrDescendantLocks) {
		t.Fatalf("release db with row lock: got %v want ErrDescendantLocks", err)
	}

	// Bottom-up order succeeds.
	if err := mgr.Release(txn, row); err != nil {
		t.Fatal(err)
	}
	if err := mgr.Release(txn, page); err != nil {
		t.Fatal(err)
	}
	if err := mgr.Release(txn, tbl); err != nil {
		t.Fatal(err)
	}
	if err := mgr.Release(txn, db); err != nil {
		t.Fatal(err)
	}
	if _, ok := txn.HeldMode(row.Name); ok {
		t.Fatal("locks still held after full release")
	}
}

func TestReleaseErrors(t *testing.T) {
	mgr := NewManager()
	db, _, _, _ := buildHierarchy(t, mgr)
	txn := mgr.Begin()
	if err := mgr.Release(txn, db); !errors.Is(err, ErrNotHeld) {
		t.Fatalf("release unheld: got %v want ErrNotHeld", err)
	}
	if err := mgr.Upgrade(txn, db, X); !errors.Is(err, ErrNotHeld) {
		t.Fatalf("upgrade unheld: got %v want ErrNotHeld", err)
	}
	if err := mgr.Commit(mgr.Begin()); err != nil {
		t.Fatal(err)
	}
	finished := mgr.Begin()
	if err := mgr.Commit(finished); err != nil {
		t.Fatal(err)
	}
	if err := mgr.Commit(finished); !errors.Is(err, ErrTxnFinished) {
		t.Fatalf("double commit: got %v want ErrTxnFinished", err)
	}
}

func TestInvalidResource(t *testing.T) {
	mgr := NewManager()
	txn := mgr.Begin()
	orphan := Resource{Level: Table, Name: "orphan"}
	if err := mgr.Acquire(txn, orphan, IS); !errors.Is(err, ErrInvalidResource) {
		t.Fatalf("orphan table: got %v want ErrInvalidResource", err)
	}
	db := Resource{Level: Database, Name: "db"}
	mustAcquire(t, mgr, txn, db, IS)
	wrong := Resource{Level: Page, Name: "db/x", Parent: "db"}
	if err := mgr.Acquire(txn, wrong, IS); !errors.Is(err, ErrInvalidResource) {
		t.Fatalf("level jump: got %v want ErrInvalidResource", err)
	}
}

func mustAcquire(t *testing.T, mgr *Manager, txn *Transaction, res Resource, mode Mode) {
	t.Helper()
	if err := mgr.Acquire(txn, res, mode); err != nil {
		t.Fatalf("Acquire(%s %s): %v", res.Name, mode, err)
	}
}
