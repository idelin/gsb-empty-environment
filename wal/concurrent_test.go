package wal

import (
	"path/filepath"
	"sync"
	"testing"
)

func TestConcurrentReadersWritersAndCheckpoints(t *testing.T) {
	w, _ := openTestWAL(t, WALMagicBE)

	// Seed one committed frame so readers always have a snapshot to take.
	if _, err := w.Append(1, 1, testPage(testPageSize, 1)); err != nil {
		t.Fatal(err)
	}

	var wg sync.WaitGroup
	stop := make(chan struct{})

	for r := 0; r < 3; r++ {
		wg.Add(1)
		go func() {
			defer wg.Done()
			buf := make([]byte, testPageSize)
			for {
				select {
				case <-stop:
					return
				default:
				}
				snap, err := w.BeginRead()
				if err != nil {
					continue
				}
				_ = snap.ReadPage(1, buf)
				_ = snap.EndRead()
			}
		}()
	}

	wg.Add(1)
	go func() {
		defer wg.Done()
		for i := 0; i < 50; i++ {
			_, _ = w.Append(1, 1, testPage(testPageSize, byte(i)))
		}
	}()

	wg.Add(1)
	go func() {
		defer wg.Done()
		for i := 0; i < 20; i++ {
			_, _ = w.Checkpoint(Passive)
		}
	}()

	for i := 0; i < 20; i++ {
		_, _ = w.Recover()
	}

	close(stop)
	wg.Wait()

	if info, err := w.Recover(); err != nil || info.CommittedFrames != w.MxFrame() {
		t.Fatalf("final state inconsistent: info=%+v err=%v mx=%d", info, err, w.MxFrame())
	}
}

func TestFileDBEndToEnd(t *testing.T) {
	dir := t.TempDir()
	dbPath := filepath.Join(dir, "main.db")
	walPath := filepath.Join(dir, "main.db-wal")

	db, err := OpenFileDB(dbPath, testPageSize)
	if err != nil {
		t.Fatal(err)
	}
	w, err := Open(walPath, db, WithPageSize(testPageSize), WithMagic(WALMagicLE))
	if err != nil {
		t.Fatal(err)
	}

	p1 := testPage(testPageSize, 0xab)
	p2 := testPage(testPageSize, 0xcd)
	if _, err := w.Append(1, 0, p1); err != nil {
		t.Fatal(err)
	}
	if _, err := w.Append(2, 2, p2); err != nil {
		t.Fatal(err)
	}

	if _, err := w.Checkpoint(Passive); err != nil {
		t.Fatal(err)
	}
	if err := w.Close(); err != nil {
		t.Fatal(err)
	}
	if err := db.Close(); err != nil {
		t.Fatal(err)
	}

	// Reopen both files and verify checkpointed pages are readable from the
	// main database and the WAL still recovers cleanly.
	db2, err := OpenFileDB(dbPath, testPageSize)
	if err != nil {
		t.Fatal(err)
	}
	if db2.PageCount() != 2 {
		t.Fatalf("main DB page count = %d, want 2", db2.PageCount())
	}
	buf := make([]byte, testPageSize)
	if err := db2.ReadPage(1, buf); err != nil || buf[0] != 0xab {
		t.Fatalf("main DB page 1 wrong: %v %x", err, buf[0])
	}
	if err := db2.ReadPage(2, buf); err != nil || buf[0] != 0xcd {
		t.Fatalf("main DB page 2 wrong: %v %x", err, buf[0])
	}

	info, err := RecoverFile(walPath)
	if err != nil {
		t.Fatal(err)
	}
	if info.CommittedFrames != 2 {
		t.Fatalf("on-disk WAL recovery = %+v", info)
	}
	if err := db2.Close(); err != nil {
		t.Fatal(err)
	}
}
