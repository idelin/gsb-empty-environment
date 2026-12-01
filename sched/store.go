package sched

import (
	"context"
	"time"
)

// SlotKey is the unique identity of one scheduled trigger: the job id plus the
// canonical scheduled instant. The lease store must enforce uniqueness of
// this pair (for example a UNIQUE(job_id, scheduled_at) constraint or a
// Redis SET NX key).
type SlotKey struct {
	JobID       string    `json:"job_id"`
	ScheduledAt time.Time `json:"scheduled_at"`
}

// String renders the key for logs and debugging.
func (k SlotKey) String() string {
	return k.JobID + "@" + k.ScheduledAt.UTC().Format(time.RFC3339Nano)
}

// SlotStatus is the lifecycle state of a slot lease.
type SlotStatus int

const (
	// SlotClaimed means the slot has been atomically claimed by an owner and
	// processing is pending or in flight (subject to the lease TTL).
	SlotClaimed SlotStatus = iota
	// SlotCompleted means the slot has been processed (or deliberately
	// suppressed by a policy) and can never be claimed again.
	SlotCompleted
)

// SlotLease is the persisted lease record for one SlotKey.
type SlotLease struct {
	Key         SlotKey    `json:"key"`
	Owner       string     `json:"owner"`
	Token       string     `json:"token"`
	Status      SlotStatus `json:"status"`
	Attempts    int        `json:"attempts"`
	ClaimedAt   time.Time  `json:"claimed_at"`
	ExpiresAt   time.Time  `json:"expires_at"`
	CompletedAt time.Time  `json:"completed_at,omitempty"`
}

// JobStore persists job definitions and their engine watermarks. Any
// production implementation must be safe for concurrent use by multiple
// scheduler replicas (a shared database or coordinated store).
type JobStore interface {
	// SaveJob inserts or replaces the whole job record.
	SaveJob(ctx context.Context, job *Job) error
	// GetJob returns a copy of the job.
	GetJob(ctx context.Context, id string) (*Job, error)
	// ListJobs returns all jobs sorted by ID for deterministic passes.
	ListJobs(ctx context.Context) ([]*Job, error)
	// DeleteJob removes a job.
	DeleteJob(ctx context.Context, id string) error
	// AdvanceWatermark moves the job watermark to max(current, wm)
	// atomically and returns the resulting watermark.
	AdvanceWatermark(ctx context.Context, id string, wm time.Time) (time.Time, error)
}

// LeaseStore is the distributed lease abstraction that guarantees at most one
// execution per (jobID, scheduledTime) slot across replicas and restarts.
//
// Implementations must make ClaimSlot atomic with respect to the unique key:
// two concurrent callers with the same key must observe exactly one winner.
// A completed slot is never claimable again; an unexpired active lease is
// held by its owner; an expired lease may be re-claimed (Attempts increments).
type LeaseStore interface {
	// ClaimSlot atomically claims key for owner with the given TTL evaluated
	// at now. The returned lease is always the current record (when the key
	// exists). won is true exactly when this call became the claim owner.
	ClaimSlot(ctx context.Context, key SlotKey, owner string, ttl time.Duration, now time.Time) (*SlotLease, bool, error)
	// CompleteSlot marks the lease token as completed.
	CompleteSlot(ctx context.Context, key SlotKey, token string) error
	// RenewSlot extends the lease TTL for the matching token.
	RenewSlot(ctx context.Context, key SlotKey, token string, ttl time.Duration, now time.Time) error
	// GetSlot returns the current lease record, or nil with nil error if absent.
	GetSlot(ctx context.Context, key SlotKey) (*SlotLease, error)
	// ListSlots returns all lease records for a job (debugging/recovery).
	ListSlots(ctx context.Context, jobID string) ([]*SlotLease, error)
}
