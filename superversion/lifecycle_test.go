package superversion

import (
	"errors"
	"os"
	"path/filepath"
	"sync"
	"testing"
)

func writeSST(t *testing.T, dir string, num uint64, size int64) string {
	t.Helper()
	path := filepath.Join(dir, SSTFileName(num))
	if err := os.WriteFile(path, make([]byte, size), 0o644); err != nil {
		t.Fatalf("write sst %d: %v", num, err)
	}
	return path
}

func sstExists(dir string, num uint64) bool {
	_, err := os.Stat(filepath.Join(dir, SSTFileName(num)))
	return err == nil
}

func TestSuperVersionRefCountingDelayedDestruction(t *testing.T) {
	dir := t.TempDir()
	sc := NewScavenger(ScavengerConfig{BytesPerSecond: 1 << 20, ChunkSize: 4})
	defer sc.Close()

	vs, err := Open(Config{Directory: dir, Scavenger: sc})
	if err != nil {
		t.Fatalf("open: %v", err)
	}
	defer vs.Close()

	num, err := vs.AllocateFileNumber()
	if err != nil {
		t.Fatalf("alloc: %v", err)
	}
	writeSST(t, dir, num, 8)
	if err := vs.FinishWrite(num); err != nil {
		t.Fatalf("finish: %v", err)
	}
	if _, err := vs.Install(VersionEdit{AddedFiles: []FileMetadata{{FileNumber: num, Size: 8}}}); err != nil {
		t.Fatalf("install: %v", err)
	}

	// A long-lived reader pins the only SST even after it is obsoleted.
	reader := vs.Current()
	if reader.Refs() < 2 {
		t.Fatalf("reader refs=%d, want >= 2", reader.Refs())
	}

	nextNum, err := vs.AllocateFileNumber()
	if err != nil {
		t.Fatalf("alloc next: %v", err)
	}
	writeSST(t, dir, nextNum, 8)
	if err := vs.FinishWrite(nextNum); err != nil {
		t.Fatalf("finish next: %v", err)
	}
	if _, err := vs.Install(VersionEdit{
		AddedFiles:   []FileMetadata{{FileNumber: nextNum, Size: 8}},
		DeletedFiles: []uint64{num},
	}); err != nil {
		t.Fatalf("compaction install: %v", err)
	}

	if !reader.IsObsolete() {
		t.Fatal("reader should be marked obsolete")
	}
	if _, ok := reader.Lookup(num); !ok {
		t.Fatal("pinned reader must retain its immutable file view")
	}
	sc.WaitIdle()
	if !sstExists(dir, num) {
		t.Fatalf("file %d was unlinked while a reader still held it", num)
	}

	reader.Unref()
	sc.WaitIdle()
	if sstExists(dir, num) {
		t.Fatalf("file %d should be reclaimed after last Unref", num)
	}
	if !sstExists(dir, nextNum) {
		t.Fatalf("live file %d must survive", nextNum)
	}
	if stats := sc.Stats(); stats.Failed != 0 || stats.Completed < 1 {
		t.Fatalf("scavenger stats: %+v", stats)
	}
}

func TestPendingPreallocationNeverSwept(t *testing.T) {
	dir := t.TempDir()
	vs, err := Open(Config{Directory: dir})
	if err != nil {
		t.Fatalf("open: %v", err)
	}
	defer vs.Close()

	pending, err := vs.AllocateFileNumber()
	if err != nil {
		t.Fatalf("alloc: %v", err)
	}
	writeSST(t, dir, pending, 4)

	ghost, err := vs.AllocateFileNumber()
	if err != nil {
		t.Fatalf("alloc ghost: %v", err)
	}
	writeSST(t, dir, ghost, 4)
	if err := vs.AbandonWrite(ghost); err != nil {
		t.Fatalf("abandon: %v", err)
	}

	orphans, err := vs.ScanOrphans(false)
	if err != nil {
		t.Fatalf("scan: %v", err)
	}
	if len(orphans) != 1 || orphans[0].FileNumber != ghost {
		t.Fatalf("orphans=%+v, want only %d", orphans, ghost)
	}
	if _, err := vs.ScanOrphans(true); err != nil {
		t.Fatalf("sweep: %v", err)
	}
	if !sstExists(dir, pending) {
		t.Fatal("active preallocated file was swept")
	}
	if sstExists(dir, ghost) {
		t.Fatal("abandoned ghost file was not swept")
	}

	// A pending preallocation can never be deleted by a committed edit.
	if _, err := vs.Install(VersionEdit{DeletedFiles: []uint64{pending}}); !errors.Is(err, ErrFilePending) {
		t.Fatalf("pending delete guard: got %v", err)
	}
	if err := vs.FinishWrite(pending); err != nil {
		t.Fatalf("finish: %v", err)
	}
}

func TestInstallValidation(t *testing.T) {
	dir := t.TempDir()
	vs, err := Open(Config{Directory: dir})
	if err != nil {
		t.Fatalf("open: %v", err)
	}
	defer vs.Close()

	num, err := vs.AllocateFileNumber()
	if err != nil {
		t.Fatalf("alloc: %v", err)
	}
	writeSST(t, dir, num, 4)
	if err := vs.FinishWrite(num); err != nil {
		t.Fatalf("finish: %v", err)
	}
	if _, err := vs.Install(VersionEdit{AddedFiles: []FileMetadata{{FileNumber: num, Size: 4}}}); err != nil {
		t.Fatalf("install: %v", err)
	}

	if _, err := vs.Install(VersionEdit{DeletedFiles: []uint64{999}}); !errors.Is(err, ErrUnknownFile) {
		t.Fatalf("unknown delete: got %v", err)
	}
	if _, err := vs.Install(VersionEdit{AddedFiles: []FileMetadata{{FileNumber: num, Size: 4}}}); !errors.Is(err, ErrFileExists) {
		t.Fatalf("duplicate add: got %v", err)
	}

	pending, err := vs.AllocateFileNumber()
	if err != nil {
		t.Fatalf("alloc pending: %v", err)
	}
	if _, err := vs.Install(VersionEdit{AddedFiles: []FileMetadata{{FileNumber: pending, Size: 1}}}); !errors.Is(err, ErrFilePending) {
		t.Fatalf("pending add: got %v", err)
	}
	if err := vs.AbandonWrite(pending); err != nil {
		t.Fatalf("abandon: %v", err)
	}
}

func TestLongReadAcrossTenCompactionRounds(t *testing.T) {
	dir := t.TempDir()
	sc := NewScavenger(ScavengerConfig{BytesPerSecond: 4 << 20, ChunkSize: 64})
	defer sc.Close()

	vs, err := Open(Config{Directory: dir, Scavenger: sc})
	if err != nil {
		t.Fatalf("open: %v", err)
	}
	defer vs.Close()

	// Seed the first committed SST.
	first, err := vs.AllocateFileNumber()
	if err != nil {
		t.Fatalf("alloc: %v", err)
	}
	writeSST(t, dir, first, 32)
	if err := vs.FinishWrite(first); err != nil {
		t.Fatalf("finish: %v", err)
	}
	if _, err := vs.Install(VersionEdit{AddedFiles: []FileMetadata{{FileNumber: first, Size: 32}}}); err != nil {
		t.Fatalf("seed install: %v", err)
	}

	// Long-lived range scans and checkpoint snapshots spanning all rounds.
	// The first snapshot pins the seed version; one more snapshot is taken
	// after each compaction so every historical view has a real reader.
	pinned := []*SuperVersion{vs.Current()}

	var allFiles []uint64
	allFiles = append(allFiles, first)

	stop := make(chan struct{})
	var wg sync.WaitGroup
	for i := 0; i < 4; i++ {
		wg.Add(1)
		go func() {
			defer wg.Done()
			for {
				select {
				case <-stop:
					return
				default:
					sv := vs.Current()
					if len(sv.Files()) == 0 {
						t.Errorf("empty current view")
					}
					sv.Unref()
				}
			}
		}()
	}

	prev := first
	const rounds = 10
	for round := 1; round <= rounds; round++ {
		num, err := vs.AllocateFileNumber()
		if err != nil {
			t.Fatalf("alloc round %d: %v", round, err)
		}
		writeSST(t, dir, num, 32)
		if err := vs.FinishWrite(num); err != nil {
			t.Fatalf("finish round %d: %v", round, err)
		}
		if _, err := vs.Install(VersionEdit{
			AddedFiles:   []FileMetadata{{FileNumber: num, Size: 32}},
			DeletedFiles: []uint64{prev},
		}); err != nil {
			t.Fatalf("install round %d: %v", round, err)
		}
		allFiles = append(allFiles, num)
		prev = num
		pinned = append(pinned, vs.Current())

		// Give the scavenger repeated chances to misbehave.
		sc.WaitIdle()
		for _, old := range allFiles[:len(allFiles)-1] {
			if !sstExists(dir, old) {
				t.Fatalf("round %d: pinned file %d was deleted early", round, old)
			}
		}
	}

	close(stop)
	wg.Wait()

	// Every historical SST must still exist because the pinned views hold refs.
	for _, num := range allFiles {
		if !sstExists(dir, num) {
			t.Fatalf("pinned SST %d missing after %d rounds", num, rounds)
		}
	}
	if _, ok := pinned[0].Lookup(first); !ok {
		t.Fatal("earliest snapshot lost its original file")
	}

	// Release all long readers; everything except the final live file is garbage.
	for _, sv := range pinned[:len(pinned)-1] {
		sv.Unref()
	}
	sc.WaitIdle()

	for _, old := range allFiles[:len(allFiles)-1] {
		if sstExists(dir, old) {
			t.Fatalf("obsolete file %d was not reclaimed", old)
		}
	}
	if !sstExists(dir, prev) {
		t.Fatal("final live file was reclaimed")
	}
	if stats := sc.Stats(); stats.Failed != 0 || stats.Completed != int64(rounds) {
		t.Fatalf("stats: %+v", stats)
	}
	pinned[len(pinned)-1].Unref()

	// Manifest replay reconstructs exactly the final view.
	if err := vs.Close(); err != nil {
		t.Fatalf("close: %v", err)
	}
	reopened, err := Open(Config{Directory: dir, Scavenger: sc})
	if err != nil {
		t.Fatalf("reopen: %v", err)
	}
	defer reopened.Close()
	sv := reopened.Current()
	defer sv.Unref()
	if sv.Sequence() != rounds+1 {
		t.Fatalf("replayed sequence=%d want %d", sv.Sequence(), rounds+1)
	}
	if len(sv.Files()) != 1 || sv.Files()[0].FileNumber != prev {
		t.Fatalf("replayed files: %+v", sv.Files())
	}
}

func TestReplayChainAndReopen(t *testing.T) {
	dir := t.TempDir()
	vs, err := Open(Config{Directory: dir})
	if err != nil {
		t.Fatalf("open: %v", err)
	}
	for i := 1; i <= 3; i++ {
		num, err := vs.AllocateFileNumber()
		if err != nil {
			t.Fatalf("alloc: %v", err)
		}
		writeSST(t, dir, num, 2)
		if err := vs.FinishWrite(num); err != nil {
			t.Fatalf("finish: %v", err)
		}
		if _, err := vs.Install(VersionEdit{AddedFiles: []FileMetadata{{FileNumber: num, Size: 2}}}); err != nil {
			t.Fatalf("install %d: %v", i, err)
		}
	}
	if err := vs.Close(); err != nil {
		t.Fatalf("close: %v", err)
	}

	reopened, err := Open(Config{Directory: dir})
	if err != nil {
		t.Fatalf("reopen: %v", err)
	}
	defer reopened.Close()
	if got := reopened.PendingNumbers(); len(got) != 0 {
		t.Fatalf("pending after reopen: %v", got)
	}
	if live := reopened.LiveFiles(); len(live) != 3 {
		t.Fatalf("live files: %+v", live)
	}
	next, err := reopened.AllocateFileNumber()
	if err != nil {
		t.Fatalf("alloc after reopen: %v", err)
	}
	if next != 4 {
		t.Fatalf("next file number=%d want 4", next)
	}
	if err := reopened.AbandonWrite(next); err != nil {
		t.Fatalf("abandon: %v", err)
	}
}

func TestRefUnderflowAndDestroyedAcquirePanic(t *testing.T) {
	dir := t.TempDir()
	vs, err := Open(Config{Directory: dir})
	if err != nil {
		t.Fatalf("open: %v", err)
	}
	defer vs.Close()

	vs.mu.Lock()
	destroyed := newSuperVersion(vs, 999, nil)
	destroyed.refs.Store(0)
	vs.mu.Unlock()

	func() {
		defer func() {
			if recover() == nil {
				t.Fatal("expected panic when acquiring a destroyed view")
			}
		}()
		destroyed.acquire()
	}()

	func() {
		defer func() {
			if recover() == nil {
				t.Fatal("expected panic on Unref underflow")
			}
		}()
		destroyed.Unref()
	}()
}
