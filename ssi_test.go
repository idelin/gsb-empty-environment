package ssi_test

import (
	"errors"
	"fmt"
	"math/rand"
	"sync"
	"testing"

	"prescreen.local/ps-9d7cecd7b2"
)

func beginTx(t *testing.T, engine *ssi.Engine) *ssi.Tx {
	t.Helper()
	tx, err := engine.Begin()
	if err != nil {
		t.Fatalf("Begin: %v", err)
	}
	return tx
}

func commitTx(t *testing.T, tx *ssi.Tx) {
	t.Helper()
	if err := tx.Commit(); err != nil {
		t.Fatalf("Commit tx %d: %v", tx.ID(), err)
	}
}

func putString(t *testing.T, tx *ssi.Tx, key, value string) {
	t.Helper()
	if err := tx.Put([]byte(key), []byte(value)); err != nil {
		t.Fatalf("Put %s: %v", key, err)
	}
}

func getString(t *testing.T, tx *ssi.Tx, key string) string {
	t.Helper()
	value, err := tx.Get([]byte(key))
	if err != nil {
		t.Fatalf("Get %s: %v", key, err)
	}
	return string(value)
}

func hasEdge(edges []ssi.ConflictEdge, reader, writer uint64) bool {
	for _, edge := range edges {
		if edge.Reader == reader && edge.Writer == writer {
			return true
		}
	}
	return false
}

func TestMVCCSnapshotDeleteAndRollback(t *testing.T) {
	engine := ssi.New()
	t.Cleanup(func() { _ = engine.Close() })

	seed := beginTx(t, engine)
	putString(t, seed, "k", "v1")
	commitTx(t, seed)

	old := beginTx(t, engine)
	if got := getString(t, old, "k"); got != "v1" {
		t.Fatalf("old snapshot = %q, want v1", got)
	}

	updater := beginTx(t, engine)
	putString(t, updater, "k", "v2")
	commitTx(t, updater)

	if got := getString(t, old, "k"); got != "v1" {
		t.Fatalf("repeat read in old snapshot = %q, want v1", got)
	}
	if err := old.Rollback(); err != nil {
		t.Fatalf("Rollback old: %v", err)
	}

	rolledBack := beginTx(t, engine)
	putString(t, rolledBack, "k", "v3")
	if err := rolledBack.Rollback(); err != nil {
		t.Fatalf("Rollback private write: %v", err)
	}

	reader := beginTx(t, engine)
	if got := getString(t, reader, "k"); got != "v2" {
		t.Fatalf("committed value = %q, want v2", got)
	}
	commitTx(t, reader)

	deleter := beginTx(t, engine)
	if err := deleter.Delete([]byte("k")); err != nil {
		t.Fatalf("Delete: %v", err)
	}
	commitTx(t, deleter)

	afterDelete := beginTx(t, engine)
	if _, err := afterDelete.Get([]byte("k")); !errors.Is(err, ssi.ErrNotFound) {
		t.Fatalf("Get deleted key error = %v, want ErrNotFound", err)
	}
	rows, err := afterDelete.Scan(nil, nil)
	if err != nil {
		t.Fatalf("Scan after delete: %v", err)
	}
	if len(rows) != 0 {
		t.Fatalf("Scan after delete returned %d rows, want 0", len(rows))
	}
	commitTx(t, afterDelete)
}

func TestClassicWriteSkew(t *testing.T) {
	t.Run("alice commit first", func(t *testing.T) {
		writeSkewScenario(t, "alice")
	})
	t.Run("bob commit first", func(t *testing.T) {
		writeSkewScenario(t, "bob")
	})
}

func writeSkewScenario(t *testing.T, firstKey string) {
	t.Helper()
	engine := ssi.New()
	t.Cleanup(func() { _ = engine.Close() })

	seed := beginTx(t, engine)
	putString(t, seed, "doctor/alice", "on")
	putString(t, seed, "doctor/bob", "on")
	commitTx(t, seed)

	aliceTx := beginTx(t, engine)
	bobTx := beginTx(t, engine)

	low := []byte("doctor/")
	high := []byte("doctor~")
	aliceRows, err := aliceTx.Scan(low, high)
	if err != nil || len(aliceRows) != 2 {
		t.Fatalf("Alice scan rows=%d err=%v, want 2", len(aliceRows), err)
	}
	bobRows, err := bobTx.Scan(low, high)
	if err != nil || len(bobRows) != 2 {
		t.Fatalf("Bob scan rows=%d err=%v, want 2", len(bobRows), err)
	}

	// Each transaction sees both doctors on call and removes the other one.
	putString(t, aliceTx, "doctor/alice", "off")
	putString(t, bobTx, "doctor/bob", "off")

	first := aliceTx
	second := bobTx
	firstKeyName := "doctor/alice"
	secondKeyName := "doctor/bob"
	if firstKey == "bob" {
		first = bobTx
		second = aliceTx
		firstKeyName = "doctor/bob"
		secondKeyName = "doctor/alice"
	}

	firstErr := first.Commit()
	if !errors.Is(firstErr, ssi.ErrSerializationFailure) {
		t.Fatalf("first commit error = %v, want ErrSerializationFailure", firstErr)
	}
	if !first.Aborted() {
		t.Fatal("first transaction was not marked aborted")
	}

	if err := second.Commit(); err != nil {
		t.Fatalf("second safe commit after cycle break failed: %v", err)
	}

	committed := beginTx(t, engine)
	firstValue := getString(t, committed, firstKeyName)
	secondValue := getString(t, committed, secondKeyName)
	commitTx(t, committed)

	if firstValue != "on" {
		t.Fatalf("aborted writer's key %s = %q, want on", firstKeyName, firstValue)
	}
	if secondValue != "off" {
		t.Fatalf("committed writer's key %s = %q, want off", secondKeyName, secondValue)
	}
}

func TestConcurrentWriteSkewCommitRace(t *testing.T) {
	engine := ssi.New()
	t.Cleanup(func() { _ = engine.Close() })

	seed := beginTx(t, engine)
	putString(t, seed, "doctor/alice", "on")
	putString(t, seed, "doctor/bob", "on")
	commitTx(t, seed)

	const workers = 2
	var wg sync.WaitGroup
	ready := make(chan struct{}, workers)
	gate := make(chan struct{})
	start := make(chan struct{})
	results := make(chan commitResult, workers)

	keys := []string{"doctor/alice", "doctor/bob"}
	for _, key := range keys {
		wg.Add(1)
		go func(key string) {
			defer wg.Done()
			<-start

			tx, err := engine.Begin()
			if err != nil {
				results <- commitResult{key: key, err: err}
				return
			}
			if _, err := tx.Scan([]byte("doctor/"), []byte("doctor~")); err != nil {
				results <- commitResult{key: key, txID: tx.ID(), err: err}
				_ = tx.Rollback()
				return
			}
			if err := tx.Put([]byte(key), []byte("off")); err != nil {
				results <- commitResult{key: key, txID: tx.ID(), err: err}
				_ = tx.Rollback()
				return
			}

			ready <- struct{}{}
			<-gate
			results <- commitResult{key: key, txID: tx.ID(), err: tx.Commit()}
		}(key)
	}

	close(start)
	<-ready
	<-ready
	close(gate)
	wg.Wait()
	close(results)

	serializationAborts := 0
	successfulCommits := 0
	for result := range results {
		switch {
		case errors.Is(result.err, ssi.ErrSerializationFailure):
			serializationAborts++
		case result.err == nil:
			successfulCommits++
		default:
			t.Errorf("concurrent write skew %s commit error: %v", result.key, result.err)
		}
	}
	if serializationAborts != 1 || successfulCommits != 1 {
		t.Fatalf("commit outcomes: aborts=%d successes=%d, want 1 and 1",
			serializationAborts, successfulCommits)
	}

	verifier := beginTx(t, engine)
	alice := getString(t, verifier, "doctor/alice")
	bob := getString(t, verifier, "doctor/bob")
	commitTx(t, verifier)
	if (alice == "off" && bob == "off") || (alice != "on" && alice != "off") ||
		(bob != "on" && bob != "off") {
		t.Fatalf("unexpected final state alice=%q bob=%q", alice, bob)
	}
	if alice == "on" && bob == "on" {
		t.Fatalf("no write survived? final alice=%q bob=%q", alice, bob)
	}
	if alice == "off" && bob == "off" {
		t.Fatalf("write skew committed both doctors off: alice=%q bob=%q", alice, bob)
	}
}

type commitResult struct {
	key  string
	txID uint64
	err  error
}

func TestThreeTransactionReadOnlyAnomaly(t *testing.T) {
	engine := ssi.New()
	t.Cleanup(func() { _ = engine.Close() })

	// Canonical read-only anomaly history:
	// T2 reads X=Y=0; T1 deposits Y=20 and commits first;
	// T3 reads X=0 and Y=20 and commits; T2 then writes X=-11.
	seed := beginTx(t, engine)
	putString(t, seed, "X", "0")
	putString(t, seed, "Y", "0")
	commitTx(t, seed)

	withdrawal := beginTx(t, engine) // T2 / pivot
	if got := getString(t, withdrawal, "X"); got != "0" {
		t.Fatalf("T2 X = %q", got)
	}
	if got := getString(t, withdrawal, "Y"); got != "0" {
		t.Fatalf("T2 Y = %q", got)
	}

	deposit := beginTx(t, engine) // T1 / T3 in chain notation
	if got := getString(t, deposit, "Y"); got != "0" {
		t.Fatalf("T1 Y before deposit = %q", got)
	}
	putString(t, deposit, "Y", "20")
	commitTx(t, deposit)

	reader := beginTx(t, engine) // read-only T3 / T1 in chain notation
	if got := getString(t, reader, "X"); got != "0" {
		t.Fatalf("RO X = %q, want mixed snapshot X=0", got)
	}
	if got := getString(t, reader, "Y"); got != "20" {
		t.Fatalf("RO Y = %q, want mixed snapshot Y=20", got)
	}
	commitTx(t, reader)

	putString(t, withdrawal, "X", "-11")

	structures := engine.DangerousStructures()
	foundChain := false
	for _, structure := range structures {
		if structure.T1 == reader.ID() &&
			structure.T2 == withdrawal.ID() &&
			structure.T3 == deposit.ID() {
			foundChain = true
		}
	}
	if !foundChain {
		t.Fatalf("dangerous chain %d -> %d -> %d not found in %+v",
			reader.ID(), withdrawal.ID(), deposit.ID(), structures)
	}
	if !withdrawal.InConflict() || !withdrawal.OutConflict() {
		t.Fatalf("pivot flags in=%v out=%v, want both true",
			withdrawal.InConflict(), withdrawal.OutConflict())
	}

	err := withdrawal.Commit()
	if !errors.Is(err, ssi.ErrSerializationFailure) {
		t.Fatalf("pivot commit error = %v, want ErrSerializationFailure", err)
	}
	if !withdrawal.Aborted() {
		t.Fatal("pivot was not aborted")
	}

	final := beginTx(t, engine)
	if got := getString(t, final, "X"); got != "0" {
		t.Fatalf("final X = %q, want 0 after pivot abort", got)
	}
	if got := getString(t, final, "Y"); got != "20" {
		t.Fatalf("final Y = %q, want 20", got)
	}
	commitTx(t, final)
}

func TestDangerousChainCommittedSinkAbortsSource(t *testing.T) {
	engine := ssi.New()
	t.Cleanup(func() { _ = engine.Close() })

	seed := beginTx(t, engine)
	putString(t, seed, "X", "0")
	putString(t, seed, "Y", "0")
	commitTx(t, seed)

	source := beginTx(t, engine) // T1: read-only source of chain
	if _, err := source.Get([]byte("X")); err != nil {
		t.Fatalf("source Get X: %v", err)
	}

	pivot := beginTx(t, engine) // T2
	if _, err := pivot.Get([]byte("Y")); err != nil {
		t.Fatalf("pivot Get Y: %v", err)
	}
	putString(t, pivot, "X", "-11") // source --rw--> pivot

	sink := beginTx(t, engine)    // T3 commits first
	putString(t, sink, "Y", "20") // pivot --rw--> sink
	commitTx(t, sink)

	if !source.Aborted() {
		t.Fatal("source T1 should be aborted when T3 commit completes the chain")
	}
	if err := source.Commit(); !errors.Is(err, ssi.ErrTxAborted) {
		t.Fatalf("source Commit after abort = %v, want ErrTxAborted", err)
	}

	if err := pivot.Commit(); err != nil {
		t.Fatalf("pivot should survive after source is removed: %v", err)
	}

	final := beginTx(t, engine)
	if got := getString(t, final, "X"); got != "-11" {
		t.Fatalf("final X = %q, want -11", got)
	}
	if got := getString(t, final, "Y"); got != "20" {
		t.Fatalf("final Y = %q, want 20", got)
	}
	commitTx(t, final)
}

func TestRangeInsertPhantomSIREADDependency(t *testing.T) {
	engine := ssi.New()
	t.Cleanup(func() { _ = engine.Close() })

	seed := beginTx(t, engine)
	putString(t, seed, "prefix/001", "Alice")
	commitTx(t, seed)

	reader := beginTx(t, engine)
	rows, err := reader.Scan([]byte("prefix/0"), []byte("prefix/9"))
	if err != nil {
		t.Fatalf("Scan: %v", err)
	}
	if len(rows) != 1 || string(rows[0].Key) != "prefix/001" {
		t.Fatalf("initial rows = %+v, want prefix/001", rows)
	}

	writer := beginTx(t, engine)
	putString(t, writer, "prefix/002", "Bob")

	edges := reader.ConflictEdges()
	if !hasEdge(edges, reader.ID(), writer.ID()) {
		t.Fatalf("phantom rw edge %d -> %d not found in %+v",
			reader.ID(), writer.ID(), edges)
	}
	if !reader.OutConflict() {
		t.Fatal("reader OutConflict should be true")
	}
	if !writer.InConflict() {
		t.Fatal("writer InConflict should be true")
	}
	if engine.SIREADLockCount() == 0 {
		t.Fatal("range SIREAD predicate lock was not retained")
	}

	// A single read/write antidependency without a dangerous chain is a safe
	// serializable ordering (reader before inserter).
	commitTx(t, reader)
	commitTx(t, writer)

	verifier := beginTx(t, engine)
	rows, err = verifier.Scan([]byte("prefix/0"), []byte("prefix/9"))
	if err != nil {
		t.Fatalf("verifier Scan: %v", err)
	}
	if len(rows) != 2 {
		t.Fatalf("after insert rows = %d, want 2", len(rows))
	}
	commitTx(t, verifier)
}

func TestSafeConcurrentDisjointTransactions(t *testing.T) {
	engine := ssi.New()
	t.Cleanup(func() { _ = engine.Close() })

	const workers = 16
	var wg sync.WaitGroup
	errorCh := make(chan error, workers*2)
	start := make(chan struct{})

	for worker := 0; worker < workers; worker++ {
		wg.Add(1)
		go func(worker int) {
			defer wg.Done()
			<-start

			key := fmt.Sprintf("safe/%02d", worker)
			tx, err := engine.Begin()
			if err != nil {
				errorCh <- err
				return
			}
			if err := tx.Put([]byte(key), []byte(fmt.Sprintf("v%d", worker))); err != nil {
				errorCh <- err
				_ = tx.Rollback()
				return
			}
			value, err := tx.Get([]byte(key))
			if err != nil || string(value) != fmt.Sprintf("v%d", worker) {
				errorCh <- fmt.Errorf("own read = %q, %v", value, err)
				_ = tx.Rollback()
				return
			}
			if err := tx.Commit(); err != nil {
				errorCh <- err
				return
			}

			update, err := engine.Begin()
			if err != nil {
				errorCh <- err
				return
			}
			if err := update.Put([]byte(key), []byte(fmt.Sprintf("v%d-updated", worker))); err != nil {
				errorCh <- err
				_ = update.Rollback()
				return
			}
			if err := update.Commit(); err != nil {
				errorCh <- err
			}
		}(worker)
	}

	close(start)
	wg.Wait()
	close(errorCh)

	for err := range errorCh {
		t.Errorf("concurrent disjoint transaction failed: %v", err)
	}
	if active := engine.ActiveTransactions(); active != 0 {
		t.Fatalf("active transactions after workload = %d, want 0", active)
	}

	verifier := beginTx(t, engine)
	for worker := 0; worker < workers; worker++ {
		key := fmt.Sprintf("safe/%02d", worker)
		if got := getString(t, verifier, key); got != fmt.Sprintf("v%d-updated", worker) {
			t.Fatalf("%s = %q", key, got)
		}
	}
	commitTx(t, verifier)
}

func TestSafeRangesDoNotConflict(t *testing.T) {
	engine := ssi.New()
	t.Cleanup(func() { _ = engine.Close() })

	seed := beginTx(t, engine)
	putString(t, seed, "range-a/1", "a1")
	putString(t, seed, "range-b/1", "b1")
	commitTx(t, seed)

	txA := beginTx(t, engine)
	txB := beginTx(t, engine)
	if rows, err := txA.Scan([]byte("range-a/"), []byte("range-a~")); err != nil || len(rows) != 1 {
		t.Fatalf("range A rows=%d err=%v", len(rows), err)
	}
	if rows, err := txB.Scan([]byte("range-b/"), []byte("range-b~")); err != nil || len(rows) != 1 {
		t.Fatalf("range B rows=%d err=%v", len(rows), err)
	}
	putString(t, txA, "range-a/new", "a2")
	putString(t, txB, "range-b/new", "b2")

	commitTx(t, txA)
	commitTx(t, txB)

	if len(engine.AllConflictEdges()) != 0 {
		t.Fatalf("disjoint ranges produced edges: %+v", engine.AllConflictEdges())
	}
}

func TestConcurrentRaceStress(t *testing.T) {
	engine := ssi.New()
	t.Cleanup(func() { _ = engine.Close() })

	seed := beginTx(t, engine)
	for i := 0; i < 24; i++ {
		putString(t, seed, fmt.Sprintf("stress/%02d", i), "seed")
	}
	commitTx(t, seed)

	const workers = 16
	const iterations = 25
	var wg sync.WaitGroup
	errorCh := make(chan error, workers*iterations*2)
	start := make(chan struct{})

	for worker := 0; worker < workers; worker++ {
		wg.Add(1)
		go func(worker int) {
			defer wg.Done()
			rng := rand.New(rand.NewSource(int64(4242 + worker)))
			<-start

			for iteration := 0; iteration < iterations; iteration++ {
				tx, err := engine.Begin()
				if err != nil {
					errorCh <- err
					continue
				}

				operations := 1 + rng.Intn(5)
				for operation := 0; operation < operations; operation++ {
					key := fmt.Sprintf("stress/%02d", rng.Intn(24))
					switch rng.Intn(5) {
					case 0:
						_, _ = tx.Get([]byte(key))
					case 1:
						_, _ = tx.Scan([]byte("stress/"), nil)
					case 2:
						_ = tx.Put([]byte(key), []byte(fmt.Sprintf("w%d-%d", worker, iteration)))
					case 3:
						_ = tx.Delete([]byte(key))
					case 4:
						_, _ = tx.Scan([]byte("stress/0"), []byte("stress/9"))
					}
				}

				err = tx.Commit()
				if err != nil {
					if !isExpectedStressError(err) {
						errorCh <- err
					}
					_ = tx.Rollback()
				}
			}
		}(worker)
	}

	close(start)
	wg.Wait()
	close(errorCh)

	for err := range errorCh {
		t.Errorf("unexpected stress error: %v", err)
	}
	if active := engine.ActiveTransactions(); active != 0 {
		t.Fatalf("active transactions after stress = %d, want 0", active)
	}
}

func isExpectedStressError(err error) bool {
	return errors.Is(err, ssi.ErrSerializationFailure) ||
		errors.Is(err, ssi.ErrWriteConflict) ||
		errors.Is(err, ssi.ErrTxAborted)
}
