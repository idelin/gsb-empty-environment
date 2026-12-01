package sched

import (
	"context"
	"fmt"
	"sort"
	"sync"
	"sync/atomic"
	"time"
)

// MemoryJobStore is an in-memory JobStore. It is safe for concurrent use and
// is the reference implementation for tests and single-process deployments.
// Use FileJobStore for durable restarts.
type MemoryJobStore struct {
	mu   sync.RWMutex
	jobs map[string]*Job
}

// NewMemoryJobStore creates an empty in-memory job store.
func NewMemoryJobStore() *MemoryJobStore {
	return &MemoryJobStore{jobs: make(map[string]*Job)}
}

// SaveJob stores a copy of job.
func (s *MemoryJobStore) SaveJob(_ context.Context, job *Job) error {
	if job == nil || job.ID == "" {
		return fmt.Errorf("sched: cannot save job without id")
	}
	copy := job.Clone()
	s.mu.Lock()
	defer s.mu.Unlock()
	s.jobs[job.ID] = copy
	return nil
}

// GetJob returns a copy of the job or nil if missing.
func (s *MemoryJobStore) GetJob(_ context.Context, id string) (*Job, error) {
	s.mu.RLock()
	defer s.mu.RUnlock()
	job, ok := s.jobs[id]
	if !ok {
		return nil, nil
	}
	return job.Clone(), nil
}

// ListJobs returns copies of all jobs sorted by ID.
func (s *MemoryJobStore) ListJobs(_ context.Context) ([]*Job, error) {
	s.mu.RLock()
	defer s.mu.RUnlock()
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

// DeleteJob removes the job; deleting a missing id is a no-op.
func (s *MemoryJobStore) DeleteJob(_ context.Context, id string) error {
	s.mu.Lock()
	defer s.mu.Unlock()
	delete(s.jobs, id)
	return nil
}

// AdvanceWatermark atomically applies max(current, wm).
func (s *MemoryJobStore) AdvanceWatermark(_ context.Context, id string, wm time.Time) (time.Time, error) {
	s.mu.Lock()
	defer s.mu.Unlock()
	job, ok := s.jobs[id]
	if !ok {
		return time.Time{}, fmt.Errorf("sched: job %q not found", id)
	}
	if wm.After(job.State.Watermark) {
		job.State.Watermark = wm
	}
	return job.State.Watermark, nil
}

// MemoryLeaseStore is an in-memory LeaseStore with a single mutex-guarded map,
// making ClaimSlot linearisable across goroutines (and therefore across
// Scheduler replicas sharing the same store).
type MemoryLeaseStore struct {
	mu    sync.Mutex
	slots map[SlotKey]*SlotLease
	seq   uint64
}

// NewMemoryLeaseStore creates an empty in-memory lease store.
func NewMemoryLeaseStore() *MemoryLeaseStore {
	return &MemoryLeaseStore{slots: make(map[SlotKey]*SlotLease)}
}

// ClaimSlot implements atomic unique-key claiming.
func (s *MemoryLeaseStore) ClaimSlot(_ context.Context, key SlotKey, owner string, ttl time.Duration, now time.Time) (*SlotLease, bool, error) {
	if ttl <= 0 {
		ttl = DefaultLeaseTTL
	}
	if now.IsZero() {
		now = time.Now().UTC()
	}

	s.mu.Lock()
	defer s.mu.Unlock()

	existing := s.slots[key]
	if existing != nil {
		snapshot := cloneLease(existing)
		if existing.Status == SlotCompleted {
			return snapshot, false, nil
		}
		if now.Before(existing.ExpiresAt) {
			// Active lease (possibly owned by another replica): contention lost.
			return snapshot, false, nil
		}
		// Expired claim: reclaim with a fresh token and increment attempts.
		existing.Owner = owner
		existing.Token = s.nextToken()
		existing.Status = SlotClaimed
		existing.Attempts++
		existing.ClaimedAt = now
		existing.ExpiresAt = now.Add(ttl)
		existing.CompletedAt = time.Time{}
		return cloneLease(existing), true, nil
	}

	lease := &SlotLease{
		Key:       key,
		Owner:     owner,
		Token:     s.nextToken(),
		Status:    SlotClaimed,
		Attempts:  1,
		ClaimedAt: now,
		ExpiresAt: now.Add(ttl),
	}
	s.slots[key] = lease
	return cloneLease(lease), true, nil
}

// CompleteSlot marks the token's lease completed.
func (s *MemoryLeaseStore) CompleteSlot(_ context.Context, key SlotKey, token string) error {
	s.mu.Lock()
	defer s.mu.Unlock()
	lease, ok := s.slots[key]
	if !ok {
		return fmt.Errorf("sched: lease for %s not found", key)
	}
	if token != "" && lease.Token != token {
		return fmt.Errorf("sched: lease token mismatch for %s", key)
	}
	lease.Status = SlotCompleted
	lease.CompletedAt = time.Now().UTC()
	return nil
}

// RenewSlot extends the expiry of a matching token.
func (s *MemoryLeaseStore) RenewSlot(_ context.Context, key SlotKey, token string, ttl time.Duration, now time.Time) error {
	if ttl <= 0 {
		ttl = DefaultLeaseTTL
	}
	s.mu.Lock()
	defer s.mu.Unlock()
	lease, ok := s.slots[key]
	if !ok {
		return fmt.Errorf("sched: lease for %s not found", key)
	}
	if token != "" && lease.Token != token {
		return fmt.Errorf("sched: lease token mismatch for %s", key)
	}
	if now.IsZero() {
		now = time.Now().UTC()
	}
	lease.ExpiresAt = now.Add(ttl)
	return nil
}

// GetSlot returns a copy of the lease or nil.
func (s *MemoryLeaseStore) GetSlot(_ context.Context, key SlotKey) (*SlotLease, error) {
	s.mu.Lock()
	defer s.mu.Unlock()
	lease, ok := s.slots[key]
	if !ok {
		return nil, nil
	}
	return cloneLease(lease), nil
}

// ListSlots returns copies of all leases for jobID sorted by scheduled time.
func (s *MemoryLeaseStore) ListSlots(_ context.Context, jobID string) ([]*SlotLease, error) {
	s.mu.Lock()
	defer s.mu.Unlock()
	var out []*SlotLease
	for _, lease := range s.slots {
		if lease.Key.JobID == jobID {
			out = append(out, cloneLease(lease))
		}
	}
	sort.Slice(out, func(i, j int) bool { return out[i].Key.ScheduledAt.Before(out[j].Key.ScheduledAt) })
	return out, nil
}

func (s *MemoryLeaseStore) nextToken() string {
	seq := atomic.AddUint64(&s.seq, 1)
	return fmt.Sprintf("lease-%d-%d", time.Now().UnixNano(), seq)
}

func cloneLease(lease *SlotLease) *SlotLease {
	if lease == nil {
		return nil
	}
	clone := *lease
	clone.Key = lease.Key
	return &clone
}
