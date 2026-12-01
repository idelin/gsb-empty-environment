package stream

import (
	"bytes"
	"encoding/gob"
	"fmt"
	"os"
	"path/filepath"
	"sort"
	"sync"
	"time"
)

// CheckpointMode selects how barriers are aligned.
type CheckpointMode int

const (
	// AlignedMode blocks each channel at its barrier and only broadcasts
	// once every channel has reached the barrier.
	AlignedMode CheckpointMode = iota
	// UnalignedMode broadcasts each barrier immediately and includes the
	// overflow buffers of blocked channels in the checkpoint state.
	UnalignedMode
)

// String returns the mode name.
func (m CheckpointMode) String() string {
	switch m {
	case AlignedMode:
		return "aligned"
	case UnalignedMode:
		return "unaligned"
	default:
		return fmt.Sprintf("checkpoint-mode-%d", int(m))
	}
}

// ChannelSnapshot is the persisted runtime state of one input channel.
type ChannelSnapshot struct {
	Name            string
	Watermark       int64
	Idle            bool
	DeliveredOffset int64
	CommittedOffset int64
	LastActivity    time.Time
	Blocked         bool
	Arrived         bool
	Buffer          []Element
}

// PendingSnapshot captures an in-flight unaligned checkpoint so recovery can
// resume barrier alignment without re-reading the sources.
type PendingSnapshot struct {
	BarrierID int64
	Arrived   map[string]bool
	Buffers   map[string][]Element
}

// Snapshot is the full atomic checkpoint of an operator.
type Snapshot struct {
	CheckpointID    int64
	Mode            CheckpointMode
	GlobalWatermark int64
	// State is a deep copy of the key-value backend at checkpoint time.
	State map[string][]byte
	// Channels holds per-channel watermarks, offsets, idle markers and,
	// for unaligned checkpoints, blocked-channel overflow buffers.
	Channels []ChannelSnapshot
	// Pending is non-nil only for unaligned checkpoints captured while
	// barriers are still aligning.
	Pending   *PendingSnapshot
	CreatedAt time.Time
}

// Encode serializes a snapshot with encoding/gob.
func (s *Snapshot) Encode() ([]byte, error) {
	var buf bytes.Buffer
	if err := gob.NewEncoder(&buf).Encode(s); err != nil {
		return nil, fmt.Errorf("stream: encode checkpoint %d: %w", s.CheckpointID, err)
	}
	return buf.Bytes(), nil
}

// DecodeSnapshot parses a gob-encoded snapshot.
func DecodeSnapshot(data []byte) (*Snapshot, error) {
	var snap Snapshot
	if err := gob.NewDecoder(bytes.NewReader(data)).Decode(&snap); err != nil {
		return nil, fmt.Errorf("stream: decode checkpoint: %w", err)
	}
	return &snap, nil
}

// CheckpointStore persists operator snapshots.
type CheckpointStore interface {
	Save(snap *Snapshot) error
	Load(id int64) (*Snapshot, error)
	Delete(id int64) error
	List() ([]int64, error)
	Latest() (*Snapshot, error)
}

// MemoryCheckpointStore keeps snapshots in memory. It is safe for concurrent
// use and is intended for tests.
type MemoryCheckpointStore struct {
	mu     sync.Mutex
	snaps  map[int64]*Snapshot
	order  []int64
	failOn bool
}

// NewMemoryCheckpointStore creates an empty in-memory store.
func NewMemoryCheckpointStore() *MemoryCheckpointStore {
	return &MemoryCheckpointStore{snaps: make(map[int64]*Snapshot)}
}

// Save stores a deep, gob round-tripped copy of snap so callers cannot
// mutate persisted state.
func (m *MemoryCheckpointStore) Save(snap *Snapshot) error {
	data, err := snap.Encode()
	if err != nil {
		return err
	}
	cp, err := DecodeSnapshot(data)
	if err != nil {
		return err
	}
	m.mu.Lock()
	defer m.mu.Unlock()
	if _, exists := m.snaps[snap.CheckpointID]; !exists {
		m.order = append(m.order, snap.CheckpointID)
	}
	m.snaps[snap.CheckpointID] = cp
	return nil
}

// Load returns a gob round-tripped copy of the stored snapshot.
func (m *MemoryCheckpointStore) Load(id int64) (*Snapshot, error) {
	m.mu.Lock()
	snap, ok := m.snaps[id]
	m.mu.Unlock()
	if !ok {
		return nil, fmt.Errorf("%w: %d", ErrCheckpointNotFound, id)
	}
	data, err := snap.Encode()
	if err != nil {
		return nil, err
	}
	return DecodeSnapshot(data)
}

// Delete removes a snapshot.
func (m *MemoryCheckpointStore) Delete(id int64) error {
	m.mu.Lock()
	defer m.mu.Unlock()
	if _, ok := m.snaps[id]; !ok {
		return fmt.Errorf("%w: %d", ErrCheckpointNotFound, id)
	}
	delete(m.snaps, id)
	for i, v := range m.order {
		if v == id {
			m.order = append(m.order[:i], m.order[i+1:]...)
			break
		}
	}
	return nil
}

// List returns stored checkpoint ids in ascending order.
func (m *MemoryCheckpointStore) List() ([]int64, error) {
	m.mu.Lock()
	defer m.mu.Unlock()
	out := make([]int64, len(m.order))
	copy(out, m.order)
	sort.Slice(out, func(i, j int) bool { return out[i] < out[j] })
	return out, nil
}

// Latest returns the most recently saved snapshot.
func (m *MemoryCheckpointStore) Latest() (*Snapshot, error) {
	m.mu.Lock()
	defer m.mu.Unlock()
	if len(m.order) == 0 {
		return nil, fmt.Errorf("%w: store is empty", ErrCheckpointNotFound)
	}
	latest := m.order[len(m.order)-1]
	snap := m.snaps[latest]
	data, err := snap.Encode()
	if err != nil {
		return nil, err
	}
	return DecodeSnapshot(data)
}

// FileCheckpointStore persists each snapshot as a gob file under Dir.
// Writes are atomic: data goes to a temporary file and is renamed into
// place, so a crash never leaves a partially written checkpoint.
type FileCheckpointStore struct {
	Dir string
}

// NewFileCheckpointStore creates a file-backed store rooted at dir.
func NewFileCheckpointStore(dir string) *FileCheckpointStore {
	return &FileCheckpointStore{Dir: dir}
}

func (f *FileCheckpointStore) path(id int64) string {
	return filepath.Join(f.Dir, fmt.Sprintf("checkpoint-%d.gob", id))
}

// Save atomically writes snap to disk.
func (f *FileCheckpointStore) Save(snap *Snapshot) error {
	if err := os.MkdirAll(f.Dir, 0o755); err != nil {
		return fmt.Errorf("stream: create checkpoint dir: %w", err)
	}
	data, err := snap.Encode()
	if err != nil {
		return err
	}
	tmp, err := os.CreateTemp(f.Dir, "checkpoint-*.tmp")
	if err != nil {
		return fmt.Errorf("stream: create temp checkpoint: %w", err)
	}
	tmpName := tmp.Name()
	if _, err := tmp.Write(data); err != nil {
		tmp.Close()
		os.Remove(tmpName)
		return fmt.Errorf("stream: write checkpoint: %w", err)
	}
	if err := tmp.Sync(); err != nil {
		tmp.Close()
		os.Remove(tmpName)
		return fmt.Errorf("stream: fsync checkpoint: %w", err)
	}
	if err := tmp.Close(); err != nil {
		os.Remove(tmpName)
		return err
	}
	if err := os.Rename(tmpName, f.path(snap.CheckpointID)); err != nil {
		os.Remove(tmpName)
		return fmt.Errorf("stream: commit checkpoint: %w", err)
	}
	return nil
}

// Load reads and decodes a snapshot from disk.
func (f *FileCheckpointStore) Load(id int64) (*Snapshot, error) {
	data, err := os.ReadFile(f.path(id))
	if err != nil {
		if os.IsNotExist(err) {
			return nil, fmt.Errorf("%w: %d", ErrCheckpointNotFound, id)
		}
		return nil, fmt.Errorf("stream: read checkpoint %d: %w", id, err)
	}
	return DecodeSnapshot(data)
}

// Delete removes a snapshot file.
func (f *FileCheckpointStore) Delete(id int64) error {
	if err := os.Remove(f.path(id)); err != nil {
		if os.IsNotExist(err) {
			return fmt.Errorf("%w: %d", ErrCheckpointNotFound, id)
		}
		return err
	}
	return nil
}

// List returns checkpoint ids found on disk in ascending order.
func (f *FileCheckpointStore) List() ([]int64, error) {
	entries, err := os.ReadDir(f.Dir)
	if err != nil {
		if os.IsNotExist(err) {
			return nil, nil
		}
		return nil, err
	}
	var ids []int64
	for _, entry := range entries {
		var id int64
		if _, err := fmt.Sscanf(entry.Name(), "checkpoint-%d.gob", &id); err == nil {
			ids = append(ids, id)
		}
	}
	sort.Slice(ids, func(i, j int) bool { return ids[i] < ids[j] })
	return ids, nil
}

// Latest returns the checkpoint with the highest id on disk.
func (f *FileCheckpointStore) Latest() (*Snapshot, error) {
	ids, err := f.List()
	if err != nil {
		return nil, err
	}
	if len(ids) == 0 {
		return nil, fmt.Errorf("%w: store is empty", ErrCheckpointNotFound)
	}
	return f.Load(ids[len(ids)-1])
}
