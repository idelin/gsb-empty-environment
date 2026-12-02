package mvto

import (
	"errors"
	"testing"
	"time"
)

type readOutcome struct {
	result ReadResult
	err    error
}

func startRead(t *Transaction, key string) <-chan readOutcome {
	ch := make(chan readOutcome, 1)
	go func() {
		result, err := t.ReadWithInfo(key)
		ch <- readOutcome{result: result, err: err}
	}()
	return ch
}

func waitForStatus(t *Transaction, want Status, timeout time.Duration) bool {
	deadline := time.Now().Add(timeout)
	for time.Now().Before(deadline) {
		if t.Status() == want {
			return true
		}
		time.Sleep(200 * time.Microsecond)
	}
	return t.Status() == want
}

func mustCommit(t *testing.T, tx *Transaction) {
	t.Helper()
	if err := tx.Commit(); err != nil {
		t.Fatalf("commit failed: %v", err)
	}
}

func mustWrite(t *testing.T, tx *Transaction, key string, value any) {
	t.Helper()
	if err := tx.Write(key, value); err != nil {
		t.Fatalf("write %q failed: %v", key, err)
	}
}

func baseValue(t *testing.T, db *DB, key string, value any) *Transaction {
	t.Helper()
	tx := db.Begin()
	mustWrite(t, tx, key, value)
	mustCommit(t, tx)
	return tx
}

func TestReadWriteCommit(t *testing.T) {
	db := New()
	writer := db.Begin()
	mustWrite(t, writer, "x", 42)
	mustCommit(t, writer)

	reader := db.Begin()
	result, err := reader.ReadWithInfo("x")
	if err != nil {
		t.Fatalf("read: %v", err)
	}
	if result.Value != 42 {
		t.Fatalf("read value = %v, want 42", result.Value)
	}
	if result.Version != writer.Timestamp() || !result.Committed {
		t.Fatalf("read result = %+v, want committed writer version", result)
	}
	if result.RTS != reader.Timestamp() {
		t.Fatalf("RTS = %d, want %d", result.RTS, reader.Timestamp())
	}
	mustCommit(t, reader)

	versions := db.Versions("x")
	if len(versions) != 1 {
		t.Fatalf("versions = %+v, want one", versions)
	}
	if versions[0].WTS != writer.Timestamp() || versions[0].RTS != reader.Timestamp() {
		t.Fatalf("version = %+v", versions[0])
	}
}

func TestMissingKeyAndOverwriteInPlace(t *testing.T) {
	db := New()
	tx := db.Begin()
	if _, err := tx.Read("missing"); !errors.Is(err, ErrNotFound) {
		t.Fatalf("missing read error = %v, want ErrNotFound", err)
	}
	mustWrite(t, tx, "x", 1)
	own, err := tx.ReadWithInfo("x")
	if err != nil || own.Value != 1 {
		t.Fatalf("read-own-write = %+v, %v", own, err)
	}
	if own.Committed {
		t.Fatalf("own pending version was reported committed: %+v", own)
	}
	mustWrite(t, tx, "x", 2)
	if versions := db.Versions("x"); len(versions) != 1 {
		t.Fatalf("overwrite created %d versions, want 1", len(versions))
	}
	mustCommit(t, tx)

	reader := db.Begin()
	if got, err := reader.Read("x"); err != nil || got != 2 {
		t.Fatalf("committed read = %v, %v", got, err)
	}
	mustCommit(t, reader)
}

func TestDirtyReadWaitsForCommit(t *testing.T) {
	db := New()
	writer := db.Begin()
	mustWrite(t, writer, "x", 2)

	reader := db.BeginReadOnly()
	ch := startRead(reader, "x")
	if !waitForStatus(reader, StatusWaiting, 2*time.Second) {
		writer.Abort()
		out := <-ch
		t.Fatalf("reader did not wait: status=%s result=%+v err=%v", reader.Status(), out.result, out.err)
	}
	if edges := db.WaitEdges(); len(edges) != 1 ||
		edges[0].Waiter != reader.ID() || edges[0].WaitingFor != writer.ID() {
		t.Fatalf("wait edges = %+v", edges)
	}

	mustCommit(t, writer)
	out := <-ch
	if out.err != nil {
		t.Fatalf("read after commit: %v", out.err)
	}
	if out.result.Value != 2 || !out.result.Committed {
		t.Fatalf("dirty read returned %+v", out.result)
	}
	if out.result.Version != writer.Timestamp() {
		t.Fatalf("read version WTS = %d, want %d", out.result.Version, writer.Timestamp())
	}
	mustCommit(t, reader)

	if stats := db.Stats(); stats.ReadWaits == 0 {
		t.Fatalf("ReadWaits = 0, want at least one")
	}
	if edges := db.WaitEdges(); len(edges) != 0 {
		t.Fatalf("wait edges after completion = %+v", edges)
	}
}

func TestWriterAbortDoesNotCascadeToWaiters(t *testing.T) {
	db := New()
	baseValue(t, db, "x", 0)

	writer := db.Begin()
	mustWrite(t, writer, "x", 1)
	r1 := db.BeginReadOnly()
	r2 := db.BeginReadOnly()
	ch1 := startRead(r1, "x")
	ch2 := startRead(r2, "x")

	if !waitForStatus(r1, StatusWaiting, 2*time.Second) ||
		!waitForStatus(r2, StatusWaiting, 2*time.Second) {
		writer.Abort()
		<-ch1
		<-ch2
		t.Fatalf("readers did not both wait: r1=%s r2=%s", r1.Status(), r2.Status())
	}

	if err := writer.Abort(); err != nil {
		t.Fatalf("writer abort: %v", err)
	}
	for i, ch := range []<-chan readOutcome{ch1, ch2} {
		out := <-ch
		if out.err != nil {
			t.Fatalf("reader %d aborted instead of falling back: %v", i+1, out.err)
		}
		if out.result.Value != 0 || !out.result.Committed {
			t.Fatalf("reader %d result = %+v, want committed base value", i+1, out.result)
		}
	}
	if r1.Status() != StatusActive || r2.Status() != StatusActive {
		t.Fatalf("readers were aborted: r1=%s r2=%s", r1.Status(), r2.Status())
	}
	mustCommit(t, r1)
	mustCommit(t, r2)

	stats := db.Stats()
	if stats.TransactionsAborted != 1 {
		t.Fatalf("aborted = %d, want only the writer", stats.TransactionsAborted)
	}
}

func TestLateWriteAgainstLaterReadAborts(t *testing.T) {
	db := New()
	baseValue(t, db, "x", 0)

	lateWriter := db.Begin()
	reader := db.Begin()
	got, err := reader.Read("x")
	if err != nil || got != 0 {
		t.Fatalf("reader = %v, %v", got, err)
	}
	mustCommit(t, reader)

	err = lateWriter.Write("x", 99)
	if !errors.Is(err, ErrConflict) {
		t.Fatalf("late write error = %v, want ErrConflict", err)
	}
	if !errors.Is(err, ErrAborted) {
		t.Fatalf("ErrConflict must also match ErrAborted")
	}
	if lateWriter.Status() != StatusAborted {
		t.Fatalf("late writer status = %s", lateWriter.Status())
	}
	if err := lateWriter.Commit(); !errors.Is(err, ErrConflict) {
		t.Fatalf("commit after conflict = %v", err)
	}
}

func TestPendingVersionRTSBlocksIntermediateWriter(t *testing.T) {
	db := New()
	baseValue(t, db, "x", 0)

	older := db.Begin()
	mustWrite(t, older, "x", 1)

	intermediate := db.Begin()

	reader := db.BeginReadOnly()
	ch := startRead(reader, "x")
	if !waitForStatus(reader, StatusWaiting, 2*time.Second) {
		older.Abort()
		<-ch
		t.Fatalf("reader did not wait on pending version")
	}

	err := intermediate.Write("x", 2)
	if !errors.Is(err, ErrConflict) {
		t.Fatalf("intermediate write error = %v, want ErrConflict", err)
	}

	older.Abort()
	out := <-ch
	if out.err != nil || out.result.Value != 0 {
		t.Fatalf("reader fallback = %+v, %v", out.result, out.err)
	}
	mustCommit(t, reader)
}

func TestOlderTimestampWriteIsInsertedInOrder(t *testing.T) {
	db := New()
	baseValue(t, db, "x", 0)

	older := db.Begin() // begins before newer, writes late
	newer := db.Begin()
	mustWrite(t, newer, "x", 1)
	mustCommit(t, newer)

	if err := older.Write("x", 2); err != nil {
		t.Fatalf("older late write unexpectedly rejected: %v", err)
	}
	mustCommit(t, older)

	versions := db.Versions("x")
	if len(versions) != 3 {
		t.Fatalf("versions = %+v, want 3", versions)
	}
	for i := 1; i < len(versions); i++ {
		if versions[i-1].WTS >= versions[i].WTS {
			t.Fatalf("version chain is not WTS ordered: %+v", versions)
		}
	}

	reader := db.Begin()
	got, err := reader.Read("x")
	if err != nil || got != 1 {
		t.Fatalf("future reader = %v, %v; want newest timestamp value", got, err)
	}
	mustCommit(t, reader)
}

func TestWaitGraphCycleDetector(t *testing.T) {
	db := New()
	a := &Transaction{db: db, id: 1, ts: 1, state: StatusWaiting}
	b := &Transaction{db: db, id: 2, ts: 2, state: StatusWaiting}
	c := &Transaction{db: db, id: 3, ts: 3, state: StatusWaiting}

	db.waitFor[a] = b
	db.waitFor[b] = c
	if db.hasWaitCycleLocked() {
		t.Fatalf("chain a->b->c must be acyclic")
	}
	if !db.wouldCycleLocked(c, a) {
		t.Fatalf("cycle a->b->c->a was not detected")
	}
	if !db.wouldCycleLocked(a, a) {
		t.Fatalf("self dependency was not detected")
	}
	d := &Transaction{db: db, id: 4, ts: 4, state: StatusWaiting}
	if db.wouldCycleLocked(d, a) {
		t.Fatalf("d->a must not report a cycle")
	}
	db.waitFor[c] = a
	if !db.hasWaitCycleLocked() {
		t.Fatalf("closed wait cycle was not detected")
	}
}

func TestReadOnlyTransaction(t *testing.T) {
	db := New()
	baseValue(t, db, "x", 7)
	tx := db.BeginReadOnly()
	if err := tx.Write("x", 8); !errors.Is(err, ErrReadOnly) {
		t.Fatalf("read-only write error = %v", err)
	}
	if tx.Status() != StatusActive {
		t.Fatalf("read-only write changed status to %s", tx.Status())
	}
	if got, err := tx.Read("x"); err != nil || got != 7 {
		t.Fatalf("read-only read = %v, %v", got, err)
	}
	mustCommit(t, tx)
}

func TestAbortWithdrawsReaderRTS(t *testing.T) {
	db := New()
	baseValue(t, db, "x", 0)

	olderWriter := db.Begin()
	reader := db.BeginReadOnly()
	if _, err := reader.Read("x"); err != nil {
		t.Fatalf("read: %v", err)
	}
	if err := reader.Abort(); err != nil {
		t.Fatalf("reader abort: %v", err)
	}

	versions := db.Versions("x")
	if len(versions) != 1 || versions[0].RTS != 0 {
		t.Fatalf("RTS was not withdrawn: %+v", versions)
	}
	if err := olderWriter.Write("x", 1); err != nil {
		t.Fatalf("write after reader abort should be allowed, got %v", err)
	}
	mustCommit(t, olderWriter)
}

func TestGarbageCollectionWatermark(t *testing.T) {
	db := New()
	baseValue(t, db, "x", 0) // WTS 1
	baseValue(t, db, "x", 2) // WTS 2

	hold := db.Begin() // TS 3; holds the watermark down

	baseValue(t, db, "x", 4) // WTS 4
	baseValue(t, db, "x", 5) // WTS 5

	if wm := db.SafeWatermark(); wm != hold.Timestamp() {
		t.Fatalf("watermark = %d, want %d", wm, hold.Timestamp())
	}
	if removed := db.CollectGarbage(); removed != 1 {
		t.Fatalf("pruned = %d, want 1 old version below watermark", removed)
	}
	versions := db.Versions("x")
	if len(versions) != 3 || versions[0].WTS != 2 || versions[1].WTS != 4 || versions[2].WTS != 5 {
		t.Fatalf("versions after GC = %+v", versions)
	}
	got, err := hold.Read("x")
	if err != nil || got != 2 {
		t.Fatalf("active reader lost floor version: %v, %v", got, err)
	}
	mustCommit(t, hold)

	if removed := db.CollectGarbage(); removed != 2 {
		t.Fatalf("final pruned = %d, want 2", removed)
	}
	versions = db.Versions("x")
	if len(versions) != 1 || versions[0].WTS != 5 || versions[0].Value != 5 {
		t.Fatalf("versions after final GC = %+v", versions)
	}
}

func TestGarbageCollectionKeepsUncommittedVersionAndFloor(t *testing.T) {
	db := New()
	baseValue(t, db, "x", 0)

	writer := db.Begin()
	mustWrite(t, writer, "x", 1)
	hold := db.Begin()

	if removed := db.CollectGarbage(); removed != 0 {
		t.Fatalf("pruned = %d, want 0 while pending version and floor are needed", removed)
	}
	versions := db.Versions("x")
	if len(versions) != 2 {
		t.Fatalf("versions = %+v, want base + pending", versions)
	}

	writer.Abort()
	got, err := hold.Read("x")
	if err != nil || got != 0 {
		t.Fatalf("fallback after pending abort = %v, %v", got, err)
	}
	mustCommit(t, hold)
}

func TestConcurrentReadersWaitingForOneWriter(t *testing.T) {
	db := New()
	baseValue(t, db, "x", 0)
	writer := db.Begin()
	mustWrite(t, writer, "x", 1)

	const n = 8
	readers := make([]*Transaction, n)
	chans := make([]<-chan readOutcome, n)
	for i := range readers {
		readers[i] = db.BeginReadOnly()
		chans[i] = startRead(readers[i], "x")
	}
	for i := range readers {
		if !waitForStatus(readers[i], StatusWaiting, 3*time.Second) {
			writer.Abort()
			t.Fatalf("reader %d did not wait", i)
		}
	}

	// Every reader may or may not have reached the wait state before commit;
	// all must still observe either the old or new committed value, never a
	// dirty value.
	mustCommit(t, writer)
	for i, ch := range chans {
		out := <-ch
		if out.err != nil {
			t.Fatalf("reader %d: %v", i, out.err)
		}
		if out.result.Value != 1 && out.result.Value != 0 {
			t.Fatalf("reader %d dirty value: %+v", i, out.result)
		}
		if out.result.Committed != true {
			t.Fatalf("reader %d saw uncommitted version", i)
		}
		mustCommit(t, readers[i])
	}
}

func TestLifecycleErrors(t *testing.T) {
	db := New()
	tx := db.Begin()
	mustWrite(t, tx, "x", 1)
	mustCommit(t, tx)

	if _, err := tx.Read("x"); !errors.Is(err, ErrTxDone) {
		t.Fatalf("read after commit = %v", err)
	}
	if err := tx.Write("x", 2); !errors.Is(err, ErrTxDone) {
		t.Fatalf("write after commit = %v", err)
	}
	if err := tx.Abort(); !errors.Is(err, ErrTxDone) {
		t.Fatalf("abort after commit = %v", err)
	}

	tx2 := db.Begin()
	if _, err := tx2.Read("x"); err != nil {
		t.Fatalf("read: %v", err)
	}
	if err := tx2.Abort(); err != nil {
		t.Fatalf("abort: %v", err)
	}
	if err := tx2.Abort(); err != nil {
		t.Fatalf("idempotent abort: %v", err)
	}
	if _, err := tx2.Read("x"); !errors.Is(err, ErrAborted) {
		t.Fatalf("read after abort = %v", err)
	}
}
