package deltamain

import (
	"bytes"
	"errors"
	"testing"
)

func mustCommit(t *testing.T, db *DB, fn func(*Txn)) {
	t.Helper()
	for attempt := 0; attempt < 100; attempt++ {
		txn := db.Begin()
		fn(txn)
		_, err := txn.Commit()
		if err == nil {
			return
		}
		if !errors.Is(err, ErrConflict) {
			t.Fatalf("unexpected commit error: %v", err)
		}
	}
	t.Fatalf("transaction did not commit after retries")
}

func TestBasicPutGetDelete(t *testing.T) {
	db := New()
	defer db.Close()

	mustCommit(t, db, func(tx *Txn) {
		tx.Put("a", []byte("1"))
		tx.Put("b", []byte("2"))
	})
	mustCommit(t, db, func(tx *Txn) {
		tx.Delete("b")
	})

	snap := db.Snapshot()
	defer snap.Close()

	if v, ok := snap.Get("a"); !ok || string(v) != "1" {
		t.Fatalf("a = %q,%v want 1,true", v, ok)
	}
	if _, ok := snap.Get("b"); ok {
		t.Fatal("deleted key b must not be visible")
	}
	if snap.Count() != 1 {
		t.Fatalf("count = %d want 1", snap.Count())
	}
}

func TestSameTransactionDeleteThenInsert(t *testing.T) {
	db := New()
	defer db.Close()

	mustCommit(t, db, func(tx *Txn) { tx.Put("k", []byte("v0")) })

	// Delete-then-insert inside one transaction: the transaction must
	// observe its own new value, while outsiders keep seeing the old one.
	tx := db.Begin()
	tx.Delete("k")
	if tx.Has("k") {
		t.Fatal("key must be hidden after buffered delete")
	}
	tx.Put("k", []byte("v1"))
	if v, ok := tx.Get("k"); !ok || string(v) != "v1" {
		t.Fatalf("own write read = %q,%v want v1,true", v, ok)
	}

	other := db.Snapshot()
	if v, ok := other.Get("k"); !ok || string(v) != "v0" {
		t.Fatalf("outsider read = %q,%v want v0,true", v, ok)
	}
	other.Close()

	if _, err := tx.Commit(); err != nil {
		t.Fatalf("commit: %v", err)
	}

	after := db.Snapshot()
	defer after.Close()
	if v, ok := after.Get("k"); !ok || string(v) != "v1" {
		t.Fatalf("post-commit read = %q,%v want v1,true", v, ok)
	}
	if got := after.Scan(); len(got) != 1 {
		t.Fatalf("scan returned %d rows want 1 (no duplicate key)", len(got))
	}
}

func TestInsertThenDeleteCancelsInsert(t *testing.T) {
	db := New()
	defer db.Close()

	mustCommit(t, db, func(tx *Txn) {
		tx.Put("fresh", []byte("x"))
		tx.Delete("fresh")
	})
	snap := db.Snapshot()
	defer snap.Close()
	if snap.Has("fresh") {
		t.Fatal("self-inserted then deleted key must not exist")
	}
}

func TestRollbackIsInvisible(t *testing.T) {
	db := New()
	defer db.Close()

	mustCommit(t, db, func(tx *Txn) { tx.Put("keep", []byte("1")) })
	tx := db.Begin()
	tx.Put("keep", []byte("2"))
	tx.Put("ghost", []byte("3"))
	tx.Rollback()

	snap := db.Snapshot()
	defer snap.Close()
	if v, ok := snap.Get("keep"); !ok || string(v) != "1" {
		t.Fatalf("keep = %q,%v want 1,true", v, ok)
	}
	if snap.Has("ghost") {
		t.Fatal("rolled back write must be invisible")
	}
}

func TestSnapshotIsolationAcrossWrites(t *testing.T) {
	db := New()
	defer db.Close()

	mustCommit(t, db, func(tx *Txn) { tx.Put("s", []byte("old")) })
	old := db.Snapshot()

	mustCommit(t, db, func(tx *Txn) { tx.Put("s", []byte("new")) })
	mustCommit(t, db, func(tx *Txn) { tx.Delete("s") })

	if v, ok := old.Get("s"); !ok || string(v) != "old" {
		t.Fatalf("old snapshot = %q,%v want old,true", v, ok)
	}
	old.Close()

	fresh := db.Snapshot()
	defer fresh.Close()
	if fresh.Has("s") {
		t.Fatal("fresh snapshot must see the delete")
	}
}

func TestWriteWriteConflict(t *testing.T) {
	db := New()
	defer db.Close()

	mustCommit(t, db, func(tx *Txn) { tx.Put("c", []byte("0")) })

	t1 := db.Begin()
	t2 := db.Begin()
	t1.Put("c", []byte("1"))
	if _, err := t1.Commit(); err != nil {
		t.Fatalf("first committer: %v", err)
	}
	t2.Put("c", []byte("2"))
	_, err := t2.Commit()
	if !errors.Is(err, ErrConflict) {
		t.Fatalf("second committer err = %v want ErrConflict", err)
	}

	snap := db.Snapshot()
	defer snap.Close()
	if v, ok := snap.Get("c"); !ok || !bytes.Equal(v, []byte("1")) {
		t.Fatalf("value after conflict = %q,%v want 1", v, ok)
	}
}
