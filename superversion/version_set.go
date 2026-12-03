package superversion

import (
	"errors"
	"fmt"
	"io"
	"os"
	"path/filepath"
	"sort"
	"sync"
)

// ManifestName is the fixed name of the durable VersionEdit log inside the
// data directory.
const ManifestName = "MANIFEST"

var (
	// ErrClosed is returned after VersionSet.Close.
	ErrClosed = errors.New("superversion: version set is closed")
	// ErrUnknownFile is returned when an edit deletes a file number that is
	// not part of the current view.
	ErrUnknownFile = errors.New("superversion: edit deletes unknown file number")
	// ErrFileExists is returned when an edit adds a number already present.
	ErrFileExists = errors.New("superversion: edit adds an existing file number")
	// ErrFilePending is returned when an edit touches a number owned by an
	// in-progress (preallocated) write.
	ErrFilePending = errors.New("superversion: file number is still being written")
)

// Config configures a VersionSet.
type Config struct {
	// Directory holds SST files and the manifest.
	Directory string
	// Scavenger receives unreferenced and orphan files. When nil, the
	// VersionSet unlinks such files directly.
	Scavenger *Scavenger
	// OnError, when set, receives non-fatal background reclamation errors.
	OnError func(error)
}

// VersionSet owns the version chain, the durable manifest and the global
// counters that decide when an SST file is safe to physically remove.
type VersionSet struct {
	dir       string
	manifest  string
	scavenger *Scavenger
	onError   func(error)

	mu          sync.Mutex
	current     *SuperVersion
	nextFileNum uint64
	lastSeq     int64

	// liveRefs counts how many live SuperVersions reference each file.
	liveRefs map[uint64]int
	// pending is the set of preallocated numbers with an in-progress write.
	pending map[uint64]struct{}

	manifestFile *os.File
	closed       bool
}

// Open replays (or creates) the manifest in dir, restores the version chain
// and performs a full orphan sweep. Reclaimed orphans are dispatched to the
// scavenger, or unlinked immediately when no scavenger is configured.
func Open(cfg Config) (*VersionSet, error) {
	if cfg.Directory == "" {
		return nil, errors.New("superversion: empty directory")
	}
	if err := os.MkdirAll(cfg.Directory, 0o755); err != nil {
		return nil, err
	}
	manifestPath := filepath.Join(cfg.Directory, ManifestName)

	mf, err := os.OpenFile(manifestPath, os.O_RDWR|os.O_CREATE, 0o644)
	if err != nil {
		return nil, err
	}

	edits, validLen, err := readEditFrames(mf)
	if err != nil {
		_ = mf.Close()
		return nil, err
	}

	// Drop any torn tail left by a crash mid-append before appending again.
	if info, statErr := mf.Stat(); statErr == nil && info.Size() != validLen {
		if err := mf.Truncate(validLen); err != nil {
			_ = mf.Close()
			return nil, err
		}
		if err := mf.Sync(); err != nil {
			_ = mf.Close()
			return nil, err
		}
		if _, err := mf.Seek(validLen, io.SeekStart); err != nil {
			_ = mf.Close()
			return nil, err
		}
	}

	vs := &VersionSet{
		dir:          cfg.Directory,
		manifest:     manifestPath,
		scavenger:    cfg.Scavenger,
		onError:      cfg.OnError,
		nextFileNum:  1,
		liveRefs:     make(map[uint64]int),
		pending:      make(map[uint64]struct{}),
		manifestFile: mf,
	}

	files := make(map[uint64]FileMetadata)
	var prev int64
	for idx, edit := range edits {
		if edit.Sequence != int64(idx+1) || edit.PrevSequence != prev {
			return nil, fmt.Errorf("%w: edit %d has seq=%d prev=%d, want seq=%d prev=%d",
				ErrEditChain, idx, edit.Sequence, edit.PrevSequence, idx+1, prev)
		}
		for _, del := range edit.DeletedFiles {
			if _, ok := files[del]; !ok {
				return nil, fmt.Errorf("%w: %d at edit %d", ErrUnknownFile, del, edit.Sequence)
			}
			delete(files, del)
		}
		for _, add := range edit.AddedFiles {
			if _, ok := files[add.FileNumber]; ok {
				return nil, fmt.Errorf("%w: %d at edit %d", ErrFileExists, add.FileNumber, edit.Sequence)
			}
			if add.Size < 0 {
				return nil, fmt.Errorf("%w: negative file size at edit %d", ErrCorruptManifest, edit.Sequence)
			}
			files[add.FileNumber] = add
			if add.FileNumber >= vs.nextFileNum {
				vs.nextFileNum = add.FileNumber + 1
			}
		}
		prev = edit.Sequence
	}
	vs.lastSeq = prev

	sv := newSuperVersion(vs, prev, files)
	vs.current = sv
	// The initial view is one live reference to each committed file.
	for num := range files {
		vs.liveRefs[num]++
	}

	// Every SST number visible on disk must move the allocator past it,
	// including ghosts that never made it into the manifest.
	entries, err := os.ReadDir(vs.dir)
	if err != nil {
		return nil, err
	}
	for _, entry := range entries {
		if entry.IsDir() {
			continue
		}
		if num, ok := parseSSTNumber(entry.Name()); ok && num >= vs.nextFileNum {
			vs.nextFileNum = num + 1
		}
	}

	orphans, err := vs.scanOrphansLocked()
	if err != nil {
		return nil, err
	}
	if err := vs.disposeFiles(orphans); err != nil {
		return nil, err
	}

	return vs, nil
}

// Current returns a referenced handle to the global SuperVersion. The caller
// must call Unref when done; the handle stays valid across later commits.
func (vs *VersionSet) Current() *SuperVersion {
	vs.mu.Lock()
	defer vs.mu.Unlock()
	return vs.current.acquire()
}

// AllocateFileNumber reserves a number for a new SST write. The number is
// considered a live preallocation and can never be orphan-swept or deleted
// until the write is finished or explicitly abandoned.
func (vs *VersionSet) AllocateFileNumber() (uint64, error) {
	vs.mu.Lock()
	defer vs.mu.Unlock()
	if vs.closed {
		return 0, ErrClosed
	}
	num := vs.nextFileNum
	vs.nextFileNum++
	vs.pending[num] = struct{}{}
	return num, nil
}

// FinishWrite marks a preallocated number as durable. It remains protected
// until a subsequent VersionEdit commits it.
func (vs *VersionSet) FinishWrite(num uint64) error {
	vs.mu.Lock()
	defer vs.mu.Unlock()
	if vs.closed {
		return ErrClosed
	}
	if _, ok := vs.pending[num]; !ok {
		return fmt.Errorf("superversion: file number %d is not pending", num)
	}
	delete(vs.pending, num)
	return nil
}

// Install durably appends edit and atomically swaps the global SuperVersion.
// AddedFiles must reference finished writes; deleted numbers must be present
// in the current view and must not be mid-write preallocations. The old
// SuperVersion stays alive until every outstanding reader releases it, and
// files whose last live reference disappears are queued for the scavenger.
func (vs *VersionSet) Install(edit VersionEdit) (*SuperVersion, error) {
	vs.mu.Lock()
	if vs.closed {
		vs.mu.Unlock()
		return nil, ErrClosed
	}

	for _, num := range edit.DeletedFiles {
		if _, pending := vs.pending[num]; pending {
			vs.mu.Unlock()
			return nil, fmt.Errorf("%w: %d", ErrFilePending, num)
		}
		if _, ok := vs.current.index[num]; !ok {
			vs.mu.Unlock()
			return nil, fmt.Errorf("%w: %d", ErrUnknownFile, num)
		}
	}
	for _, add := range edit.AddedFiles {
		if _, pending := vs.pending[add.FileNumber]; pending {
			vs.mu.Unlock()
			return nil, fmt.Errorf("%w: %d is still being written", ErrFilePending, add.FileNumber)
		}
		if _, ok := vs.current.index[add.FileNumber]; ok {
			vs.mu.Unlock()
			return nil, fmt.Errorf("%w: %d", ErrFileExists, add.FileNumber)
		}
		if add.Size < 0 {
			vs.mu.Unlock()
			return nil, errors.New("superversion: negative file size in edit")
		}
	}

	nextSeq := vs.lastSeq + 1
	edit.Sequence = nextSeq
	edit.PrevSequence = vs.lastSeq

	// Durable commit first: the in-memory swap must never outrun the log.
	frame := edit.encodedFrame()
	if _, err := vs.manifestFile.Write(frame); err != nil {
		vs.mu.Unlock()
		return nil, err
	}
	if err := vs.manifestFile.Sync(); err != nil {
		vs.mu.Unlock()
		return nil, err
	}
	if err := syncDirectory(vs.dir); err != nil {
		vs.mu.Unlock()
		return nil, err
	}

	nextFiles := make(map[uint64]FileMetadata, len(vs.current.index)+len(edit.AddedFiles))
	for num, meta := range vs.current.index {
		nextFiles[num] = meta
	}

	// Every file carried into the new view gains one more live reference;
	// the old view keeps its own references until its last reader Unrefs.
	for _, add := range edit.AddedFiles {
		nextFiles[add.FileNumber] = add
	}
	for _, num := range edit.DeletedFiles {
		delete(nextFiles, num)
	}
	for _, meta := range nextFiles {
		vs.liveRefs[meta.FileNumber]++
	}

	next := newSuperVersion(vs, nextSeq, nextFiles)
	old := vs.current
	old.obsolete.Store(true)
	vs.current = next
	vs.lastSeq = nextSeq
	vs.mu.Unlock()

	// Release the VersionSet's reference to the old view outside the lock;
	// it is destroyed here only when no reader ever acquired it.
	old.Unref()
	return next, nil
}

// ScanOrphans performs a full directory scan and returns the SST files whose
// numbers belong to no live version and to no in-progress preallocation.
// With sweep=true they are also handed to the scavenger (or unlinked).
func (vs *VersionSet) ScanOrphans(sweep bool) ([]FileMetadata, error) {
	vs.mu.Lock()
	orphans, err := vs.scanOrphansLocked()
	vs.mu.Unlock()
	if err != nil {
		return nil, err
	}
	if sweep {
		if err := vs.disposeFiles(orphans); err != nil {
			return nil, err
		}
	}
	return orphans, nil
}

func (vs *VersionSet) scanOrphansLocked() ([]FileMetadata, error) {
	entries, err := os.ReadDir(vs.dir)
	if err != nil {
		return nil, err
	}
	var orphans []FileMetadata
	for _, entry := range entries {
		if entry.IsDir() {
			continue
		}
		num, ok := parseSSTNumber(entry.Name())
		if !ok {
			continue
		}
		if _, live := vs.liveRefs[num]; live {
			continue
		}
		if _, pending := vs.pending[num]; pending {
			// Active preallocation: never touch an in-progress write.
			continue
		}
		info, err := entry.Info()
		if err != nil {
			return nil, err
		}
		orphans = append(orphans, FileMetadata{FileNumber: num, Size: info.Size()})
	}
	sort.Slice(orphans, func(i, j int) bool { return orphans[i].FileNumber < orphans[j].FileNumber })
	return orphans, nil
}

// PendingNumbers returns a snapshot of in-progress preallocated numbers.
func (vs *VersionSet) PendingNumbers() []uint64 {
	vs.mu.Lock()
	defer vs.mu.Unlock()
	out := make([]uint64, 0, len(vs.pending))
	for num := range vs.pending {
		out = append(out, num)
	}
	sort.Slice(out, func(i, j int) bool { return out[i] < out[j] })
	return out
}

// LiveFiles returns a snapshot of files referenced by the current view.
func (vs *VersionSet) LiveFiles() []FileMetadata {
	vs.mu.Lock()
	defer vs.mu.Unlock()
	out := make([]FileMetadata, 0, len(vs.current.index))
	for _, meta := range vs.current.index {
		out = append(out, meta)
	}
	sort.Slice(out, func(i, j int) bool { return out[i].FileNumber < out[j].FileNumber })
	return out
}

// Close shuts down the version set and releases its manifest handle. The
// committed current view and any reader-pinned views remain valid in memory
// until their references are released; the scavenger is not drained here so
// callers retain control over its lifecycle (including crash simulations).
func (vs *VersionSet) Close() error {
	vs.mu.Lock()
	if vs.closed {
		vs.mu.Unlock()
		return ErrClosed
	}
	vs.closed = true
	mf := vs.manifestFile
	vs.manifestFile = nil
	vs.mu.Unlock()

	if mf != nil {
		return mf.Close()
	}
	return nil
}

// destroySuperVersion runs when the last reference to an obsolete view is
// released. It decrements the global live count of every file in that view;
// files reaching zero across all live views become garbage.
func (vs *VersionSet) destroySuperVersion(sv *SuperVersion) {
	var garbage []FileMetadata

	vs.mu.Lock()
	for _, meta := range sv.files {
		vs.liveRefs[meta.FileNumber]--
		if vs.liveRefs[meta.FileNumber] <= 0 {
			delete(vs.liveRefs, meta.FileNumber)
			garbage = append(garbage, meta)
		}
	}
	vs.mu.Unlock()

	if len(garbage) == 0 {
		return
	}
	if err := vs.disposeFiles(garbage); err != nil && vs.onError != nil {
		vs.onError(err)
	}
}

// disposeFiles hands garbage to the rate-limited scavenger. Without one it
// unlinks directly so the package remains usable standalone.
func (vs *VersionSet) disposeFiles(files []FileMetadata) error {
	if len(files) == 0 {
		return nil
	}
	if vs.scavenger != nil {
		jobs := make([]ScavengeJob, 0, len(files))
		for _, meta := range files {
			jobs = append(jobs, ScavengeJob{
				Path:       filepath.Join(vs.dir, SSTFileName(meta.FileNumber)),
				FileNumber: meta.FileNumber,
				Size:       meta.Size,
			})
		}
		return vs.scavenger.Enqueue(jobs)
	}
	for _, meta := range files {
		path := filepath.Join(vs.dir, SSTFileName(meta.FileNumber))
		if err := os.Remove(path); err != nil && !os.IsNotExist(err) {
			return err
		}
	}
	return nil
}

// syncDirectory fsyncs the directory so recent file creations and unlinks
// are durable across power loss.
func syncDirectory(dir string) error {
	d, err := os.Open(dir)
	if err != nil {
		return err
	}
	defer d.Close()
	return d.Sync()
}

// AbandonWrite releases a preallocated number without committing it. The
// caller is responsible for having removed any partial on-disk file first;
// if one remains it becomes eligible for the next orphan sweep.
func (vs *VersionSet) AbandonWrite(num uint64) error {
	vs.mu.Lock()
	defer vs.mu.Unlock()
	if vs.closed {
		return ErrClosed
	}
	if _, ok := vs.pending[num]; !ok {
		return fmt.Errorf("superversion: file number %d is not pending", num)
	}
	delete(vs.pending, num)
	return nil
}
