package ssi

import "testing"

func TestWatermarkRetainsVersionChainAndSIREADLocks(t *testing.T) {
	engine := New()
	t.Cleanup(func() { _ = engine.Close() })

	seed, err := engine.Begin()
	if err != nil {
		t.Fatal(err)
	}
	if err := seed.Put([]byte("k"), []byte("v1")); err != nil {
		t.Fatal(err)
	}
	if err := seed.Commit(); err != nil {
		t.Fatal(err)
	}

	oldReader, err := engine.Begin()
	if err != nil {
		t.Fatal(err)
	}
	if _, err := oldReader.Get([]byte("k")); err != nil {
		t.Fatal(err)
	}

	updater, err := engine.Begin()
	if err != nil {
		t.Fatal(err)
	}
	if err := updater.Put([]byte("k"), []byte("v2")); err != nil {
		t.Fatal(err)
	}
	if err := updater.Commit(); err != nil {
		t.Fatal(err)
	}

	if watermark := engine.OldestActiveSnapshot(); watermark != 1 {
		t.Fatalf("watermark = %d, want 1", watermark)
	}
	chain := engine.versions["k"]
	if len(chain) != 2 {
		t.Fatalf("version chain length = %d, want 2 for old snapshot", len(chain))
	}
	if engine.SIREADLockCount() != 1 {
		t.Fatalf("SIREAD locks = %d, want old point lock", engine.SIREADLockCount())
	}

	committedRangeReader, err := engine.Begin()
	if err != nil {
		t.Fatal(err)
	}
	rows, err := committedRangeReader.Scan(nil, nil)
	if err != nil || len(rows) != 1 || string(rows[0].Value) != "v2" {
		t.Fatalf("range rows=%+v err=%v", rows, err)
	}
	if err := committedRangeReader.Commit(); err != nil {
		t.Fatal(err)
	}

	// The old active transaction still has snapshot 1, so both versions and
	// the committed range predicate must remain.
	if len(engine.versions["k"]) != 2 {
		t.Fatalf("chain after committed reader = %d, want 2", len(engine.versions["k"]))
	}
	if locks := engine.SIREADLockCount(); locks != 2 {
		t.Fatalf("SIREAD locks = %d, want old point plus retained range", locks)
	}

	if err := oldReader.Commit(); err != nil {
		t.Fatalf("old reader commit: %v", err)
	}

	if chain := engine.versions["k"]; len(chain) != 1 {
		t.Fatalf("chain after all active finished = %d, want latest only", len(chain))
	}
	if got := string(engine.versions["k"][0].value); got != "v2" {
		t.Fatalf("remaining version = %q, want v2", got)
	}
	if locks := engine.SIREADLockCount(); locks != 0 {
		t.Fatalf("SIREAD locks after watermark advance = %d, want 0", locks)
	}
	if active := engine.ActiveTransactions(); active != 0 {
		t.Fatalf("active transactions = %d, want 0", active)
	}
}

func TestRollbackClearsPredicateGraph(t *testing.T) {
	engine := New()
	t.Cleanup(func() { _ = engine.Close() })

	seed, _ := engine.Begin()
	if err := seed.Put([]byte("k"), []byte("v")); err != nil {
		t.Fatal(err)
	}
	if err := seed.Commit(); err != nil {
		t.Fatal(err)
	}

	reader, _ := engine.Begin()
	if _, err := reader.Scan([]byte("k"), []byte("k\x00")); err != nil {
		t.Fatal(err)
	}
	writer, _ := engine.Begin()
	if err := writer.Put([]byte("k"), []byte("new")); err != nil {
		t.Fatal(err)
	}
	if len(engine.AllConflictEdges()) != 1 {
		t.Fatalf("edges before rollback = %+v, want 1", engine.AllConflictEdges())
	}

	if err := reader.Rollback(); err != nil {
		t.Fatal(err)
	}
	if len(engine.AllConflictEdges()) != 0 {
		t.Fatalf("edges after reader rollback = %+v", engine.AllConflictEdges())
	}
	if reader.OutConflict() {
		t.Fatal("reader out flag was not recomputed")
	}
	if writer.InConflict() {
		t.Fatal("writer in flag was not recomputed after edge removal")
	}
	if err := writer.Rollback(); err != nil {
		t.Fatal(err)
	}
}
