package skverify

import (
	"encoding/json"
	"errors"
	"fmt"
	"os"
	"path/filepath"
	"sync"
)

// CounterStore persists the last accepted signature counter per key.
//
// Implementations must be safe for concurrent use. Get returns
// (0, false, nil) when the key has no recorded counter yet. Set records
// the newest accepted counter and must make it durable before returning
// nil when persistence is required.
type CounterStore interface {
	Get(keyID string) (counter uint32, found bool, err error)
	Set(keyID string, counter uint32) error
}

// MemoryCounterStore is an in-memory CounterStore suitable for tests and
// single-process services. It is safe for concurrent use.
type MemoryCounterStore struct {
	mu       sync.RWMutex
	counters map[string]uint32
}

// NewMemoryCounterStore creates an empty in-memory counter store.
func NewMemoryCounterStore() *MemoryCounterStore {
	return &MemoryCounterStore{counters: make(map[string]uint32)}
}

// Get returns the stored counter for keyID.
func (s *MemoryCounterStore) Get(keyID string) (uint32, bool, error) {
	if s == nil {
		return 0, false, fmt.Errorf("%w: nil memory store", ErrCounterStore)
	}
	s.mu.RLock()
	defer s.mu.RUnlock()
	counter, found := s.counters[keyID]
	return counter, found, nil
}

// Set stores counter for keyID.
func (s *MemoryCounterStore) Set(keyID string, counter uint32) error {
	if s == nil {
		return fmt.Errorf("%w: nil memory store", ErrCounterStore)
	}
	s.mu.Lock()
	defer s.mu.Unlock()
	if s.counters == nil {
		s.counters = make(map[string]uint32)
	}
	s.counters[keyID] = counter
	return nil
}

// Snapshot returns a copy of all stored counters, primarily for testing and
// diagnostics.
func (s *MemoryCounterStore) Snapshot() map[string]uint32 {
	s.mu.RLock()
	defer s.mu.RUnlock()
	out := make(map[string]uint32, len(s.counters))
	for keyID, counter := range s.counters {
		out[keyID] = counter
	}
	return out
}

// counterFile is the on-disk JSON layout of FileCounterStore.
type counterFile struct {
	Version  int               `json:"version"`
	Counters map[string]uint32 `json:"counters"`
}

// FileCounterStore is a durable CounterStore backed by a JSON file.
//
// Writes are atomic: the new content is written to a temporary file in the
// same directory, fsynced and renamed over the target. The file is loaded
// lazily at construction; a missing file starts an empty store.
//
// All methods are safe for concurrent goroutines within one process.
// Multiple processes sharing one file should add external file locking or
// supply a CounterStore implementation with cross-process synchronization.
type FileCounterStore struct {
	path     string
	mu       sync.Mutex
	counters map[string]uint32
}

// NewFileCounterStore opens (or initializes) the JSON counter file at path.
// A missing file is not an error; the first Set creates it.
func NewFileCounterStore(path string) (*FileCounterStore, error) {
	if path == "" {
		return nil, fmt.Errorf("%w: empty path", ErrCounterStore)
	}
	store := &FileCounterStore{
		path:     path,
		counters: make(map[string]uint32),
	}

	if dir := filepath.Dir(path); dir != "" {
		if err := os.MkdirAll(dir, 0o755); err != nil {
			return nil, fmt.Errorf("%w: create directory %s: %v", ErrCounterStore, dir, err)
		}
	}

	data, err := os.ReadFile(path)
	if err != nil {
		if errors.Is(err, os.ErrNotExist) {
			return store, nil
		}
		return nil, fmt.Errorf("%w: read %s: %v", ErrCounterStore, path, err)
	}

	var file counterFile
	if err := json.Unmarshal(data, &file); err != nil {
		return nil, fmt.Errorf("%w: parse %s: %v", ErrCounterStore, path, err)
	}
	if file.Counters != nil {
		store.counters = file.Counters
	}
	return store, nil
}

// Path returns the backing file path.
func (s *FileCounterStore) Path() string { return s.path }

// Get returns the stored counter for keyID.
func (s *FileCounterStore) Get(keyID string) (uint32, bool, error) {
	s.mu.Lock()
	defer s.mu.Unlock()
	counter, found := s.counters[keyID]
	return counter, found, nil
}

// Set updates the counter and durably rewrites the JSON file.
func (s *FileCounterStore) Set(keyID string, counter uint32) error {
	s.mu.Lock()
	defer s.mu.Unlock()
	s.counters[keyID] = counter
	return s.flushLocked()
}

// Snapshot returns a copy of the in-memory counters.
func (s *FileCounterStore) Snapshot() map[string]uint32 {
	s.mu.Lock()
	defer s.mu.Unlock()
	out := make(map[string]uint32, len(s.counters))
	for keyID, counter := range s.counters {
		out[keyID] = counter
	}
	return out
}

func (s *FileCounterStore) flushLocked() error {
	file := counterFile{Version: 1, Counters: s.counters}
	data, err := json.MarshalIndent(file, "", "  ")
	if err != nil {
		return fmt.Errorf("%w: encode: %v", ErrCounterStore, err)
	}
	data = append(data, '\n')

	dir := filepath.Dir(s.path)
	tmp, err := os.CreateTemp(dir, ".sk-counters-*.json.tmp")
	if err != nil {
		return fmt.Errorf("%w: create temp file in %s: %v", ErrCounterStore, dir, err)
	}
	tmpName := tmp.Name()
	cleanup := true
	defer func() {
		if cleanup {
			_ = os.Remove(tmpName)
		}
	}()

	if _, err := tmp.Write(data); err != nil {
		_ = tmp.Close()
		return fmt.Errorf("%w: write temp file: %v", ErrCounterStore, err)
	}
	if err := tmp.Sync(); err != nil {
		_ = tmp.Close()
		return fmt.Errorf("%w: sync temp file: %v", ErrCounterStore, err)
	}
	if err := tmp.Close(); err != nil {
		return fmt.Errorf("%w: close temp file: %v", ErrCounterStore, err)
	}
	if err := os.Rename(tmpName, s.path); err != nil {
		return fmt.Errorf("%w: rename to %s: %v", ErrCounterStore, s.path, err)
	}
	cleanup = false
	return nil
}
