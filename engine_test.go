package mvcc

import (
	"errors"
	"testing"
)

func mustPut(t *testing.T, db *DB, key string, value any) {
	t.Helper()
	tx := db.Begin()
	if err := tx.Put(key, value); err != nil {
		t.Fatalf("seed Put(%q): %v", key, err)
	}
	if err := tx.Commit(); err != nil {
		t.Fatalf("seed Commit: %v", err)
	}
}

func TestMVCCVisibilityAndFirstCommitterWins(t *testing.T) {
	db := NewDB()
	defer db.Close()
	mustPut(t, db, "account", "100")

	t1, err := db.BeginTx()
	if err != nil {
		t.Fatal(err)
	}
	t2, err := db.BeginTx()
	if err != nil {
		t.Fatal(err)
	}

	if err := t1.Update("account", "90"); err != nil {
		t.Fatalf("t1 Update: %v", err)
	}
	value, err := t2.Get("account")
	if err != nil {
		t.Fatalf("t2 Get: %v", err)
	}
	if value != "100" {
		t.Fatalf("t2 observed uncommitted value %v, want 100", value)
	}

	if err := t2.Update("account", "80"); !errors.Is(err, ErrWriteConflict) {
		t.Fatalf("t2 Update error = %v, want ErrWriteConflict", err)
	}
	if t2.Status() != StatusAborted {
		t.Fatalf("write-conflict transaction status = %s, want ABORTED", t2.Status())
	}
	if err := t1.Commit(); err != nil {
		t.Fatalf("t1 Commit: %v", err)
	}

	check := db.Begin()
	value, err = check.Get("account")
	if err != nil {
		t.Fatalf("check Get: %v", err)
	}
	if value != "90" {
		t.Fatalf("committed value = %v, want 90", value)
	}
	if err := check.Commit(); err != nil {
		t.Fatalf("check Commit: %v", err)
	}
}

func TestSnapshotScanIsolation(t *testing.T) {
	db := NewDB()
	defer db.Close()
	mustPut(t, db, "a", "1")
	mustPut(t, db, "b", "2")
	mustPut(t, db, "c", "3")

	writer := db.Begin()
	reader := db.Begin()

	if err := writer.Update("b", "20"); err != nil {
		t.Fatal(err)
	}
	if err := writer.Delete("c"); err != nil {
		t.Fatal(err)
	}
	if err := writer.Insert("d", "4"); err != nil {
		t.Fatal(err)
	}

	rows, err := reader.Scan("a", "e")
	if err != nil {
		t.Fatalf("Scan: %v", err)
	}
	want := []KV{{Key: "a", Value: "1"}, {Key: "b", Value: "2"}, {Key: "c", Value: "3"}}
	if len(rows) != len(want) {
		t.Fatalf("scan rows = %#v, want %#v", rows, want)
	}
	for i := range want {
		if rows[i] != want[i] {
			t.Fatalf("scan rows = %#v, want %#v", rows, want)
		}
	}

	if err := writer.Commit(); err != nil {
		t.Fatalf("writer Commit: %v", err)
	}
	if err := reader.Commit(); err != nil {
		t.Fatalf("reader Commit: %v", err)
	}

	check := db.Begin()
	rows, err = check.Scan("a", "e")
	if err != nil {
		t.Fatal(err)
	}
	want = []KV{{Key: "a", Value: "1"}, {Key: "b", Value: "20"}, {Key: "d", Value: "4"}}
	if len(rows) != len(want) {
		t.Fatalf("new snapshot rows = %#v, want %#v", rows, want)
	}
	for i := range want {
		if rows[i] != want[i] {
			t.Fatalf("new snapshot rows = %#v, want %#v", rows, want)
		}
	}
	if err := check.Commit(); err != nil {
		t.Fatal(err)
	}
}

func TestWriteSkewAbortsOneTransaction(t *testing.T) {
	for _, first := range []string{"t1", "t2"} {
		t.Run(first+" commits first", func(t *testing.T) {
			db := NewDB()
			defer db.Close()
			mustPut(t, db, "x", "100")
			mustPut(t, db, "y", "100")

			t1 := db.Begin()
			t2 := db.Begin()
			if _, err := t1.Get("x"); err != nil {
				t.Fatal(err)
			}
			if _, err := t2.Get("y"); err != nil {
				t.Fatal(err)
			}
			if err := t1.Put("y", "90"); err != nil {
				t.Fatal(err)
			}
			if err := t2.Put("x", "90"); err != nil {
				t.Fatal(err)
			}

			var err1, err2 error
			if first == "t1" {
				err1 = t1.Commit()
				err2 = t2.Commit()
			} else {
				err2 = t2.Commit()
				err1 = t1.Commit()
			}
			successes := 0
			failures := 0
			for _, err := range []error{err1, err2} {
				if err == nil {
					successes++
				} else if errors.Is(err, ErrSerializationFailure) {
					failures++
				} else {
					t.Fatalf("unexpected commit error: %v", err)
				}
			}
			if successes != 1 || failures != 1 {
				t.Fatalf("commits = (%v, %v), want exactly one success and one serialization failure", err1, err2)
			}
		})
	}
}

func TestEmptyRangePredicateCatchesPhantomWriteSkew(t *testing.T) {
	db := NewDB()
	defer db.Close()
	mustPut(t, db, "k", "old")

	t1 := db.Begin()
	t2 := db.Begin()

	rows, err := t1.Scan("m", "n")
	if err != nil {
		t.Fatal(err)
	}
	if len(rows) != 0 {
		t.Fatalf("empty range returned %#v", rows)
	}
	if _, err := t2.Get("k"); err != nil {
		t.Fatal(err)
	}

	if err := t1.Put("k", "new"); err != nil {
		t.Fatalf("t1 Put: %v", err)
	}
	if err := t2.Insert("m1", "phantom"); err != nil {
		t.Fatalf("t2 Insert: %v", err)
	}

	t1Info := t1.Info()
	if !containsID(t1Info.OutConflicts, t2.ID) {
		t.Fatalf("t1 out conflicts = %v, want edge to t2", t1Info.OutConflicts)
	}
	t2Info := t2.Info()
	if !containsID(t2Info.OutConflicts, t1.ID) {
		t.Fatalf("t2 out conflicts = %v, want edge to t1", t2Info.OutConflicts)
	}
	if len(t1Info.SIREADLocks) != 1 || t1Info.SIREADLocks[0].Kind != LockRange {
		t.Fatalf("t1 locks = %#v, want one range lock", t1Info.SIREADLocks)
	}

	if err := t1.Commit(); err != nil {
		t.Fatalf("t1 Commit: %v", err)
	}
	if err := t2.Commit(); !errors.Is(err, ErrSerializationFailure) {
		t.Fatalf("t2 Commit error = %v, want ErrSerializationFailure", err)
	}

	check := db.Begin()
	defer check.Abort()
	value, err := check.Get("k")
	if err != nil || value != "new" {
		t.Fatalf("committed k = %v, %v; want new", value, err)
	}
	if _, err := check.Get("m1"); !errors.Is(err, ErrKeyNotFound) {
		t.Fatalf("aborted phantom row visible, Get error = %v", err)
	}
}

func TestDangerousStructureAbortsActivePivot(t *testing.T) {
	db := NewDB()
	defer db.Close()
	mustPut(t, db, "x", "0")
	mustPut(t, db, "y", "0")

	a := db.Begin()
	p := db.Begin()
	b := db.Begin()

	if _, err := a.Get("x"); err != nil {
		t.Fatal(err)
	}
	if err := p.Update("x", "1"); err != nil {
		t.Fatal(err)
	}
	if _, err := p.Get("y"); err != nil {
		t.Fatal(err)
	}
	if err := b.Update("y", "1"); err != nil {
		t.Fatal(err)
	}

	if !containsID(a.Info().OutConflicts, p.ID) {
		t.Fatalf("missing A ->rw P edge")
	}
	if !containsID(p.Info().OutConflicts, b.ID) {
		t.Fatalf("missing P ->rw B edge")
	}

	// B is T3 and commits first. P is still active, so SSI must abort P.
	if err := b.Commit(); err != nil {
		t.Fatalf("T3 Commit: %v", err)
	}
	if p.Status() != StatusAborted {
		t.Fatalf("pivot status = %s, want ABORTED", p.Status())
	}
	if err := p.Commit(); !errors.Is(err, ErrSerializationFailure) {
		t.Fatalf("pivot Commit error = %v, want ErrSerializationFailure", err)
	}
	if err := a.Commit(); err != nil {
		t.Fatalf("T1 read-only Commit after pivot abort: %v", err)
	}

	check := db.Begin()
	defer check.Abort()
	if got, _ := check.Get("x"); got != "0" {
		t.Fatalf("aborted pivot x = %v, want 0", got)
	}
	if got, _ := check.Get("y"); got != "1" {
		t.Fatalf("committed T3 y = %v, want 1", got)
	}
}

func TestThreeTransactionReadOnlyAnomalyIsPrevented(t *testing.T) {
	for _, first := range []string{"t2", "t3"} {
		t.Run(first+" commits first", func(t *testing.T) {
			db := NewDB()
			defer db.Close()
			mustPut(t, db, "x", "0")
			mustPut(t, db, "y", "0")

			ro := db.Begin()
			t2 := db.Begin()
			t3 := db.Begin()

			if _, err := ro.Get("x"); err != nil {
				t.Fatal(err)
			}
			if _, err := ro.Get("y"); err != nil {
				t.Fatal(err)
			}
			if _, err := t2.Get("x"); err != nil {
				t.Fatal(err)
			}
			if _, err := t3.Get("y"); err != nil {
				t.Fatal(err)
			}
			if err := t2.Update("y", "1"); err != nil {
				t.Fatal(err)
			}
			if err := t3.Update("x", "1"); err != nil {
				t.Fatal(err)
			}

			var err2, err3 error
			if first == "t2" {
				err2 = t2.Commit()
				err3 = t3.Commit()
			} else {
				err3 = t3.Commit()
				err2 = t2.Commit()
			}
			successes := 0
			failures := 0
			for _, err := range []error{err2, err3} {
				if err == nil {
					successes++
				} else if errors.Is(err, ErrSerializationFailure) {
					failures++
				} else {
					t.Fatalf("unexpected commit error: %v", err)
				}
			}
			if successes != 1 || failures != 1 {
				t.Fatalf("rw commits = (%v, %v), want exactly one aborted", err2, err3)
			}
			if err := ro.Commit(); err != nil {
				t.Fatalf("read-only Commit: %v", err)
			}
			if !ro.ReadOnly() {
				t.Fatal("ro.ReadOnly() = false")
			}
		})
	}
}

func TestReadOnlyAnomalyUsesRetainedCommittedSIREAD(t *testing.T) {
	db := NewDB()
	defer db.Close()
	mustPut(t, db, "x", "0")
	mustPut(t, db, "y", "0")

	writerY := db.Begin()
	writerX := db.Begin()

	// Build T3 ->rw writerY before writerY commits.
	if _, err := writerY.Get("x"); err != nil {
		t.Fatal(err)
	}
	if _, err := writerX.Get("y"); err != nil {
		t.Fatal(err)
	}
	if err := writerY.Update("y", "1"); err != nil {
		t.Fatal(err)
	}
	if err := writerY.Commit(); err != nil {
		t.Fatalf("writerY Commit: %v", err)
	}
	if info, ok := db.TxInfo(writerY.ID); !ok || len(info.SIREADLocks) != 1 {
		t.Fatalf("retained writerY SIREAD locks = %#v, want 1", info.SIREADLocks)
	}

	// This read-only transaction sees writerY's new y, but writerX is still
	// uncommitted, so it reads old x.
	ro := db.Begin()
	if got, _ := ro.Get("y"); got != "1" {
		t.Fatalf("ro y = %v, want 1", got)
	}
	if got, _ := ro.Get("x"); got != "0" {
		t.Fatalf("ro x = %v, want 0", got)
	}

	// The late edge writerY ->rw writerX closes a dangerous structure with
	// writerY as the first committer. writerX is the active pivot and must stop.
	if err := writerX.Update("x", "1"); !errors.Is(err, ErrSerializationFailure) {
		t.Fatalf("writerX Update error = %v, want ErrSerializationFailure", err)
	}
	if writerX.Status() != StatusAborted {
		t.Fatalf("writerX status = %s, want ABORTED", writerX.Status())
	}
	if err := ro.Commit(); err != nil {
		t.Fatalf("read-only Commit: %v", err)
	}

	check := db.Begin()
	defer check.Abort()
	if got, _ := check.Get("x"); got != "0" {
		t.Fatalf("x = %v, want aborted writerX value not visible", got)
	}
	if got, _ := check.Get("y"); got != "1" {
		t.Fatalf("y = %v, want committed writerY value", got)
	}
}

func TestCommittedSIREADLocksAreRetainedUntilSafe(t *testing.T) {
	db := NewDB()
	defer db.Close()
	mustPut(t, db, "a", "1")

	older := db.Begin() // older snapshot prevents immediate safe GC
	reader := db.Begin()
	if _, err := reader.Get("a"); err != nil {
		t.Fatal(err)
	}
	if err := reader.Commit(); err != nil {
		t.Fatal(err)
	}
	if got := db.SIREADLockCount(); got != 1 {
		t.Fatalf("SIREAD locks after commit = %d, want 1 retained for older snapshot", got)
	}
	if got := db.SafeSnapshotSeq(); got != reader.CommitSeq() {
		// The older snapshot can still see every commit made before it began.
		if got > reader.CommitSeq() {
			t.Fatalf("safe snapshot seq = %d, want no later than %d", got, reader.CommitSeq())
		}
	}

	// The older transaction writes after the reader committed. The retained
	// SIREAD lock must still create the rw edge reader -> writer.
	if err := older.Update("a", "2"); err != nil {
		t.Fatalf("older Update: %v", err)
	}
	in, out, ok := db.Conflicts(reader.ID)
	if !ok || len(in) != 0 || len(out) != 1 || out[0] != older.ID {
		t.Fatalf("reader conflicts = in:%v out:%v, want one edge to older", in, out)
	}
	if got := db.ConflictEdgeCount(); got != 1 {
		t.Fatalf("conflict edges = %d, want 1", got)
	}

	if err := older.Commit(); err != nil {
		t.Fatalf("older Commit: %v", err)
	}
	if got := db.SIREADLockCount(); got != 0 {
		t.Fatalf("SIREAD locks after safe snapshot advanced = %d, want 0", got)
	}
	if got := db.ConflictEdgeCount(); got != 0 {
		t.Fatalf("conflict edges after safe snapshot advanced = %d, want 0", got)
	}
}

func TestImmediateGCWhenNoOlderSnapshot(t *testing.T) {
	db := NewDB()
	defer db.Close()
	mustPut(t, db, "a", "1")

	reader := db.Begin()
	if _, err := reader.Get("a"); err != nil {
		t.Fatal(err)
	}
	if err := reader.Commit(); err != nil {
		t.Fatal(err)
	}
	if got := db.SIREADLockCount(); got != 0 {
		t.Fatalf("SIREAD locks = %d, want immediate safe GC", got)
	}
}

func TestRetentionUsesCommitTimeNotOnlyXID(t *testing.T) {
	db := NewDB()
	defer db.Close()
	mustPut(t, db, "a", "1")

	reader := db.Begin()
	later := db.Begin() // higher XID, but its snapshot predates reader's commit
	if _, err := reader.Get("a"); err != nil {
		t.Fatal(err)
	}
	if err := reader.Commit(); err != nil {
		t.Fatal(err)
	}
	if got := db.SIREADLockCount(); got != 1 {
		t.Fatalf("SIREAD locks = %d, want retention for active pre-commit snapshot", got)
	}
	if err := later.Abort(); err != nil {
		t.Fatal(err)
	}
	if got := db.SIREADLockCount(); got != 0 {
		t.Fatalf("SIREAD locks after pre-commit snapshot ended = %d, want 0", got)
	}
}

func TestPointReadOfMissingKeyLocksGap(t *testing.T) {
	db := NewDB()
	defer db.Close()

	reader := db.Begin()
	if _, err := reader.Get("gap"); !errors.Is(err, ErrKeyNotFound) {
		t.Fatalf("Get missing error = %v, want ErrKeyNotFound", err)
	}
	writer := db.Begin()
	if err := writer.Insert("gap", "filled"); err != nil {
		t.Fatal(err)
	}

	in, out, ok := db.Conflicts(reader.ID)
	if !ok || len(in) != 0 || len(out) != 1 || out[0] != writer.ID {
		t.Fatalf("reader conflicts = in:%v out:%v, want edge to writer", in, out)
	}
	if err := writer.Commit(); err != nil {
		t.Fatal(err)
	}
	if err := reader.Commit(); err != nil {
		t.Fatal(err)
	}
}

func TestReadSeesConcurrentWriteThatHappenedFirst(t *testing.T) {
	db := NewDB()
	defer db.Close()
	mustPut(t, db, "a", "before")

	writer := db.Begin()
	reader := db.Begin()
	if err := writer.Update("a", "after"); err != nil {
		t.Fatal(err)
	}

	value, err := reader.Get("a")
	if err != nil {
		t.Fatal(err)
	}
	if value != "before" {
		t.Fatalf("reader saw %v, want old snapshot value", value)
	}
	in, out, ok := db.Conflicts(reader.ID)
	if !ok || len(in) != 0 || len(out) != 1 || out[0] != writer.ID {
		t.Fatalf("reader conflicts = in:%v out:%v, want edge to active writer", in, out)
	}

	if err := writer.Abort(); err != nil {
		t.Fatal(err)
	}
	if got := db.ConflictEdgeCount(); got != 0 {
		t.Fatalf("aborted writer left %d conflict edges", got)
	}
	if err := reader.Commit(); err != nil {
		t.Fatal(err)
	}
}

func TestReadAfterConcurrentCommitStillBuildsEdge(t *testing.T) {
	db := NewDB()
	defer db.Close()
	mustPut(t, db, "a", "before")

	reader := db.Begin()
	writer := db.Begin()
	if err := writer.Update("a", "after"); err != nil {
		t.Fatal(err)
	}
	if err := writer.Commit(); err != nil {
		t.Fatal(err)
	}

	value, err := reader.Get("a")
	if err != nil {
		t.Fatal(err)
	}
	if value != "before" {
		t.Fatalf("reader saw %v, want old snapshot value", value)
	}
	_, out, ok := db.Conflicts(reader.ID)
	if !ok || len(out) != 1 || out[0] != writer.ID {
		t.Fatalf("reader out conflicts = %v, want committed writer", out)
	}
	if err := reader.Commit(); err != nil {
		t.Fatal(err)
	}
}

func TestStaleWriterCannotOverwriteNewerCommit(t *testing.T) {
	db := NewDB()
	defer db.Close()
	mustPut(t, db, "a", "0")

	first := db.Begin()
	stale := db.Begin()
	if err := first.Update("a", "1"); err != nil {
		t.Fatal(err)
	}
	if err := first.Commit(); err != nil {
		t.Fatal(err)
	}
	if err := stale.Update("a", "2"); !errors.Is(err, ErrWriteConflict) {
		t.Fatalf("stale Update error = %v, want ErrWriteConflict", err)
	}

	check := db.Begin()
	defer check.Abort()
	if got, _ := check.Get("a"); got != "1" {
		t.Fatalf("value = %v, want first committed value 1", got)
	}
}

func TestExplicitReadOnlyRejectsWrites(t *testing.T) {
	db := NewDB()
	defer db.Close()
	tx, err := db.BeginWithOptions(TxnOptions{ReadOnly: true})
	if err != nil {
		t.Fatal(err)
	}
	if err := tx.Put("a", "1"); !errors.Is(err, ErrReadOnly) {
		t.Fatalf("Put error = %v, want ErrReadOnly", err)
	}
	if err := tx.Commit(); err != nil {
		t.Fatalf("Commit: %v", err)
	}
}

func TestConcurrentTransactionsAreRaceFree(t *testing.T) {
	db := NewDB()
	defer db.Close()
	for i := 0; i < 16; i++ {
		mustPut(t, db, string(rune('a'+i)), "0")
	}

	done := make(chan struct{}, 64)
	for i := 0; i < 64; i++ {
		go func(i int) {
			defer func() { done <- struct{}{} }()
			tx := db.Begin()
			key := string(rune('a' + i%16))
			_, _ = tx.Get(key)
			_ = tx.Update(key, string(rune('0'+i%10)))
			_ = tx.Commit()
		}(i)
	}
	for i := 0; i < 64; i++ {
		<-done
	}
}

func containsID(ids []TxnID, want TxnID) bool {
	for _, id := range ids {
		if id == want {
			return true
		}
	}
	return false
}
