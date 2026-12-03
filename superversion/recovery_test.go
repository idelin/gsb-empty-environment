package superversion

import (
	"os"
	"path/filepath"
	"testing"
)

// TestCrashRecoveryOrphanSweep simulates a process crash without graceful
// shutdown: a committed SST, an uncommitted preallocation ghost, a random
// SST-shaped ghost and a torn manifest tail. Restart must replay committed
// edits, drop the torn tail and reclaim exactly the orphan numbers while
// preserving all committed files.
func TestCrashRecoveryOrphanSweep(t *testing.T) {
	dir := t.TempDir()
	sc := NewScavenger(ScavengerConfig{BytesPerSecond: 2 << 20, ChunkSize: 32})

	vs, err := Open(Config{Directory: dir, Scavenger: sc})
	if err != nil {
		t.Fatalf("open: %v", err)
	}

	committed, err := vs.AllocateFileNumber()
	if err != nil {
		t.Fatalf("alloc committed: %v", err)
	}
	writeSST(t, dir, committed, 24)
	if err := vs.FinishWrite(committed); err != nil {
		t.Fatalf("finish committed: %v", err)
	}
	if _, err := vs.Install(VersionEdit{AddedFiles: []FileMetadata{{FileNumber: committed, Size: 24}}}); err != nil {
		t.Fatalf("install committed: %v", err)
	}

	// Preallocated but never committed: memory state vanishes on crash.
	ghostPending, err := vs.AllocateFileNumber()
	if err != nil {
		t.Fatalf("alloc pending ghost: %v", err)
	}
	writeSST(t, dir, ghostPending, 12)

	// Simulate a hard crash: close the manifest only, bypassing VersionSet
	// shutdown and leaving the pending registration behind in memory.
	vs.mu.Lock()
	mf := vs.manifestFile
	vs.mu.Unlock()
	if err := mf.Close(); err != nil {
		t.Fatalf("hard close manifest: %v", err)
	}

	// A ghost whose number never appeared in any manifest or registry.
	stray := uint64(4242)
	writeSST(t, dir, stray, 9)

	// Tear the manifest with a partial frame, as if the crash hit mid-append.
	manifest := filepath.Join(dir, ManifestName)
	f, err := os.OpenFile(manifest, os.O_WRONLY|os.O_APPEND, 0o644)
	if err != nil {
		t.Fatalf("open manifest: %v", err)
	}
	if _, err := f.Write([]byte("VEDI" + "\x00\x00\x00\xff" + "torn")); err != nil {
		t.Fatalf("append torn frame: %v", err)
	}
	if err := f.Close(); err != nil {
		t.Fatalf("close manifest: %v", err)
	}

	reopened, err := Open(Config{Directory: dir, Scavenger: sc})
	if err != nil {
		t.Fatalf("restart after crash: %v", err)
	}
	defer reopened.Close()

	sc.WaitIdle()

	if sstExists(dir, ghostPending) {
		t.Fatalf("uncommitted preallocation ghost %d survived restart", ghostPending)
	}
	if sstExists(dir, stray) {
		t.Fatalf("stray ghost %d survived restart", stray)
	}
	if !sstExists(dir, committed) {
		t.Fatalf("committed file %d was mistaken for an orphan", committed)
	}

	sv := reopened.Current()
	defer sv.Unref()
	if sv.Sequence() != 1 {
		t.Fatalf("replayed sequence=%d want 1", sv.Sequence())
	}
	if _, ok := sv.Lookup(committed); !ok {
		t.Fatalf("committed file missing from replayed view")
	}
	if orphans, err := reopened.ScanOrphans(false); err != nil || len(orphans) != 0 {
		t.Fatalf("orphans after sweep: %+v err=%v", orphans, err)
	}

	// File number allocator advances past every number seen on disk.
	nextNum, err := reopened.AllocateFileNumber()
	if err != nil {
		t.Fatalf("alloc after crash: %v", err)
	}
	if nextNum <= stray {
		t.Fatalf("next number %d must exceed highest observed %d", nextNum, stray)
	}

	// A new edit appends cleanly onto the repaired manifest and survives a
	// second restart.
	writeSST(t, dir, nextNum, 5)
	if err := reopened.FinishWrite(nextNum); err != nil {
		t.Fatalf("finish next: %v", err)
	}
	if _, err := reopened.Install(VersionEdit{AddedFiles: []FileMetadata{{FileNumber: nextNum, Size: 5}}}); err != nil {
		t.Fatalf("install after crash: %v", err)
	}
	if err := reopened.Close(); err != nil {
		t.Fatalf("close: %v", err)
	}

	second, err := Open(Config{Directory: dir, Scavenger: sc})
	if err != nil {
		t.Fatalf("second restart: %v", err)
	}
	defer second.Close()
	view := second.Current()
	defer view.Unref()
	if view.Sequence() != 2 || len(view.Files()) != 2 {
		t.Fatalf("second restart view: seq=%d files=%+v", view.Sequence(), view.Files())
	}
	sc.Close()
}

// TestOpenSweepsOrphansWithoutScavenger verifies the no-scavenger fallback
// still reclaims ghosts directly during startup.
func TestOpenSweepsOrphansWithoutScavenger(t *testing.T) {
	dir := t.TempDir()
	vs, err := Open(Config{Directory: dir})
	if err != nil {
		t.Fatalf("open: %v", err)
	}
	num, err := vs.AllocateFileNumber()
	if err != nil {
		t.Fatalf("alloc: %v", err)
	}
	writeSST(t, dir, num, 3)
	if err := vs.FinishWrite(num); err != nil {
		t.Fatalf("finish: %v", err)
	}
	if _, err := vs.Install(VersionEdit{AddedFiles: []FileMetadata{{FileNumber: num, Size: 3}}}); err != nil {
		t.Fatalf("install: %v", err)
	}
	ghost := uint64(77)
	writeSST(t, dir, ghost, 3)
	if err := vs.Close(); err != nil {
		t.Fatalf("close: %v", err)
	}

	reopened, err := Open(Config{Directory: dir})
	if err != nil {
		t.Fatalf("reopen: %v", err)
	}
	if sstExists(dir, ghost) {
		t.Fatal("orphan not unlinked without scavenger")
	}
	if !sstExists(dir, num) {
		t.Fatal("committed file removed during fallback sweep")
	}

	view := reopened.Current()
	if len(view.Files()) != 1 || view.Files()[0].FileNumber != num {
		t.Fatalf("replayed view: %+v", view.Files())
	}
	view.Unref()
}

// TestOrphanIgnoresNonSSTNames ensures unrelated files are never touched.
func TestOrphanIgnoresNonSSTNames(t *testing.T) {
	dir := t.TempDir()
	vs, err := Open(Config{Directory: dir})
	if err != nil {
		t.Fatalf("open: %v", err)
	}
	defer vs.Close()

	other := filepath.Join(dir, "WAL-0001.log")
	if err := os.WriteFile(other, []byte("x"), 0o644); err != nil {
		t.Fatalf("write wal: %v", err)
	}
	orphans, err := vs.ScanOrphans(true)
	if err != nil {
		t.Fatalf("scan: %v", err)
	}
	if len(orphans) != 0 {
		t.Fatalf("unexpected orphans: %+v", orphans)
	}
	if _, err := os.Stat(other); err != nil {
		t.Fatalf("non-SST file was removed: %v", err)
	}
}
