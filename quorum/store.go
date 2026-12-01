package quorum

import (
	"encoding/json"
	"errors"
	"fmt"
	"os"
	"path/filepath"
	"sort"
	"sync"
)

// Store is the durable per-replica state surface. Implementations must make
// SetPromiseEpoch and Put survive a replica restart (the simulation restarts
// a Node but keeps the same Store instance; FileStore additionally survives
// process restart).
type Store interface {
	// PromiseEpoch returns the durable promised_epoch.
	PromiseEpoch() uint64
	// SetPromiseEpoch durably records a new promised_epoch.
	SetPromiseEpoch(epoch uint64) error
	// Get returns the current record for a block.
	Get(block BlockID) (Record, bool)
	// Put durably stores a record. The replica protocol is responsible for
	// version ordering; Store simply persists what it is given.
	Put(rec Record) error
	// All returns all persisted records, sorted by BlockID.
	All() []Record
	// Close releases any resources.
	Close() error
}

// MemoryStore is an in-process durable store. Its state survives a Node
// restart as long as the same MemoryStore instance is reused, which models
// a replica restart that keeps its local disk.
type MemoryStore struct {
	mu      sync.RWMutex
	promise uint64
	blocks  map[BlockID]Record
}

// NewMemoryStore creates an empty memory store.
func NewMemoryStore() *MemoryStore {
	return &MemoryStore{blocks: make(map[BlockID]Record)}
}

// PromiseEpoch implements Store.
func (s *MemoryStore) PromiseEpoch() uint64 {
	s.mu.RLock()
	defer s.mu.RUnlock()
	return s.promise
}

// SetPromiseEpoch implements Store.
func (s *MemoryStore) SetPromiseEpoch(epoch uint64) error {
	s.mu.Lock()
	defer s.mu.Unlock()
	if epoch < s.promise {
		return fmt.Errorf("quorum: promised_epoch cannot move backwards: %d -> %d", s.promise, epoch)
	}
	s.promise = epoch
	return nil
}

// Get implements Store.
func (s *MemoryStore) Get(block BlockID) (Record, bool) {
	s.mu.RLock()
	defer s.mu.RUnlock()
	rec, ok := s.blocks[block]
	if !ok {
		return Record{}, false
	}
	return rec.Copy(), true
}

// Put implements Store.
func (s *MemoryStore) Put(rec Record) error {
	s.mu.Lock()
	defer s.mu.Unlock()
	s.blocks[rec.Block] = rec.Copy()
	return nil
}

// All implements Store.
func (s *MemoryStore) All() []Record {
	s.mu.RLock()
	defer s.mu.RUnlock()
	out := make([]Record, 0, len(s.blocks))
	for _, rec := range s.blocks {
		out = append(out, rec.Copy())
	}
	sort.Slice(out, func(i, j int) bool { return out[i].Block < out[j].Block })
	return out
}

// Close implements Store.
func (s *MemoryStore) Close() error { return nil }

// fileSnapshot is the on-disk JSON layout of FileStore.
type fileSnapshot struct {
	Promise uint64   `json:"promised_epoch"`
	Records []Record `json:"records"`
}

// FileStore is a zero-dependency file-backed Store. Every mutation rewrites
// the snapshot atomically (temp file + rename), so promised_epoch and block
// records survive process and replica restarts.
type FileStore struct {
	mu      sync.Mutex
	path    string
	promise uint64
	blocks  map[BlockID]Record
}

// OpenFileStore opens (or creates) the store file at path.
func OpenFileStore(path string) (*FileStore, error) {
	s := &FileStore{path: path, blocks: make(map[BlockID]Record)}
	raw, err := os.ReadFile(path)
	if err != nil {
		if errors.Is(err, os.ErrNotExist) {
			if dir := filepath.Dir(path); dir != "" {
				if mkErr := os.MkdirAll(dir, 0o755); mkErr != nil {
					return nil, mkErr
				}
			}
			return s, nil
		}
		return nil, err
	}
	var snap fileSnapshot
	if err := json.Unmarshal(raw, &snap); err != nil {
		return nil, fmt.Errorf("quorum: parse store %s: %w", path, err)
	}
	s.promise = snap.Promise
	for _, rec := range snap.Records {
		s.blocks[rec.Block] = rec
	}
	return s, nil
}

// PromiseEpoch implements Store.
func (s *FileStore) PromiseEpoch() uint64 {
	s.mu.Lock()
	defer s.mu.Unlock()
	return s.promise
}

// SetPromiseEpoch implements Store.
func (s *FileStore) SetPromiseEpoch(epoch uint64) error {
	s.mu.Lock()
	defer s.mu.Unlock()
	if epoch < s.promise {
		return fmt.Errorf("quorum: promised_epoch cannot move backwards: %d -> %d", s.promise, epoch)
	}
	s.promise = epoch
	return s.persistLocked()
}

// Get implements Store.
func (s *FileStore) Get(block BlockID) (Record, bool) {
	s.mu.Lock()
	defer s.mu.Unlock()
	rec, ok := s.blocks[block]
	if !ok {
		return Record{}, false
	}
	return rec.Copy(), true
}

// Put implements Store.
func (s *FileStore) Put(rec Record) error {
	s.mu.Lock()
	defer s.mu.Unlock()
	s.blocks[rec.Block] = rec.Copy()
	return s.persistLocked()
}

// All implements Store.
func (s *FileStore) All() []Record {
	s.mu.Lock()
	defer s.mu.Unlock()
	out := make([]Record, 0, len(s.blocks))
	for _, rec := range s.blocks {
		out = append(out, rec.Copy())
	}
	sort.Slice(out, func(i, j int) bool { return out[i].Block < out[j].Block })
	return out
}

// Close implements Store.
func (s *FileStore) Close() error { return nil }

// Path returns the backing file path.
func (s *FileStore) Path() string { return s.path }

func (s *FileStore) persistLocked() error {
	snap := fileSnapshot{Promise: s.promise, Records: make([]Record, 0, len(s.blocks))}
	for _, rec := range s.blocks {
		snap.Records = append(snap.Records, rec.Copy())
	}
	sort.Slice(snap.Records, func(i, j int) bool { return snap.Records[i].Block < snap.Records[j].Block })
	raw, err := json.MarshalIndent(&snap, "", "  ")
	if err != nil {
		return err
	}
	tmp := s.path + ".tmp"
	if err := os.WriteFile(tmp, raw, 0o600); err != nil {
		return err
	}
	return os.Rename(tmp, s.path)
}
