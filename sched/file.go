package sched

import (
	"context"
	"encoding/json"
	"fmt"
	"os"
	"path/filepath"
	"sort"
	"sync"
	"time"
)

// FileJobStore is a durable JobStore that persists all job records as a single
// JSON file (jobs.json) in dir. Writes are atomic via temp-file + rename, so
// a process crash never leaves a torn job file. It is intended for
// single-node or shared-filesystem deployments and for crash-recovery tests;
// multi-replica production deployments should back JobStore with a database.
type FileJobStore struct {
	mu   sync.Mutex
	path string
	jobs map[string]*Job
}

type jobFile struct {
	Version int    `json:"version"`
	Jobs    []*Job `json:"jobs"`
}

// NewFileJobStore opens (or creates) dir/jobs.json and loads existing records.
func NewFileJobStore(dir string) (*FileJobStore, error) {
	if err := os.MkdirAll(dir, 0o755); err != nil {
		return nil, fmt.Errorf("sched: create job store dir %q: %w", dir, err)
	}
	store := &FileJobStore{
		path: filepath.Join(dir, "jobs.json"),
		jobs: make(map[string]*Job),
	}
	data, err := os.ReadFile(store.path)
	switch {
	case err == nil:
		var record jobFile
		if err := json.Unmarshal(data, &record); err != nil {
			return nil, fmt.Errorf("sched: parse %s: %w", store.path, err)
		}
		for _, job := range record.Jobs {
			if job != nil && job.ID != "" {
				store.jobs[job.ID] = job
			}
		}
	case os.IsNotExist(err):
		// Empty store; persist an initial file so the path is observable.
		if err := store.persistLocked(); err != nil {
			return nil, err
		}
	default:
		return nil, fmt.Errorf("sched: read %s: %w", store.path, err)
	}
	return store, nil
}

// Path returns the backing JSON file path.
func (s *FileJobStore) Path() string { return s.path }

// SaveJob inserts or replaces a job and flushes the file.
func (s *FileJobStore) SaveJob(_ context.Context, job *Job) error {
	if job == nil || job.ID == "" {
		return fmt.Errorf("sched: cannot save job without id")
	}
	s.mu.Lock()
	defer s.mu.Unlock()
	s.jobs[job.ID] = job.Clone()
	return s.persistLocked()
}

// GetJob returns a copy of the job or nil.
func (s *FileJobStore) GetJob(_ context.Context, id string) (*Job, error) {
	s.mu.Lock()
	defer s.mu.Unlock()
	job, ok := s.jobs[id]
	if !ok {
		return nil, nil
	}
	return job.Clone(), nil
}

// ListJobs returns copies sorted by ID.
func (s *FileJobStore) ListJobs(_ context.Context) ([]*Job, error) {
	s.mu.Lock()
	defer s.mu.Unlock()
	ids := make([]string, 0, len(s.jobs))
	for id := range s.jobs {
		ids = append(ids, id)
	}
	sort.Strings(ids)
	out := make([]*Job, 0, len(ids))
	for _, id := range ids {
		out = append(out, s.jobs[id].Clone())
	}
	return out, nil
}

// DeleteJob removes a job and flushes.
func (s *FileJobStore) DeleteJob(_ context.Context, id string) error {
	s.mu.Lock()
	defer s.mu.Unlock()
	delete(s.jobs, id)
	return s.persistLocked()
}

// AdvanceWatermark applies max(current, wm) and flushes.
func (s *FileJobStore) AdvanceWatermark(_ context.Context, id string, wm time.Time) (time.Time, error) {
	s.mu.Lock()
	defer s.mu.Unlock()
	job, ok := s.jobs[id]
	if !ok {
		return time.Time{}, fmt.Errorf("sched: job %q not found", id)
	}
	if wm.After(job.State.Watermark) {
		job.State.Watermark = wm
		if err := s.persistLocked(); err != nil {
			return job.State.Watermark, err
		}
	}
	return job.State.Watermark, nil
}

// persistLocked writes the full record atomically. Callers must hold s.mu.
func (s *FileJobStore) persistLocked() error {
	ids := make([]string, 0, len(s.jobs))
	for id := range s.jobs {
		ids = append(ids, id)
	}
	sort.Strings(ids)
	record := jobFile{Version: 1, Jobs: make([]*Job, 0, len(ids))}
	for _, id := range ids {
		record.Jobs = append(record.Jobs, s.jobs[id].Clone())
	}
	data, err := json.MarshalIndent(record, "", "  ")
	if err != nil {
		return fmt.Errorf("sched: encode jobs: %w", err)
	}
	dir := filepath.Dir(s.path)
	tmp, err := os.CreateTemp(dir, ".jobs-*.tmp")
	if err != nil {
		return fmt.Errorf("sched: create temp file: %w", err)
	}
	tmpName := tmp.Name()
	defer os.Remove(tmpName) // no-op after successful rename
	if _, err := tmp.Write(data); err != nil {
		_ = tmp.Close()
		return fmt.Errorf("sched: write temp file: %w", err)
	}
	if err := tmp.Chmod(0o644); err != nil {
		_ = tmp.Close()
		return fmt.Errorf("sched: chmod temp file: %w", err)
	}
	if err := tmp.Close(); err != nil {
		return fmt.Errorf("sched: close temp file: %w", err)
	}
	if err := os.Rename(tmpName, s.path); err != nil {
		return fmt.Errorf("sched: rename temp file: %w", err)
	}
	return nil
}
