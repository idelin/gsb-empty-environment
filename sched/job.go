// Package sched implements an importable, zero-external-dependency periodic
// job scheduling engine built on top of the cron package.
//
// It provides:
//   - Persistent job definitions through the JobStore abstraction (with an
//     in-memory implementation and a JSON file-backed implementation).
//   - A distributed-lease abstraction (LeaseStore) whose atomic ClaimSlot
//     operation is keyed by the unique pair (JobID, ScheduledAt), so multiple
//     scheduler replicas can compete for the same trigger slot and at most
//     one execution wins.
//   - Configurable per-job concurrency policies (Allow, Forbid, Replace).
//   - Configurable misfire recovery policies (SkipAll, FireOnceNow,
//     CatchUpAllWithLimit) with exact slot generation.
//   - A Clock interface with a virtual clock for deterministic DST,
//     contention and crash-recovery tests.
package sched

import (
	"errors"
	"fmt"
	"strings"
	"sync"
	"time"

	"prescreen.local/ps-59d261043b/cron"
)

// ConcurrencyPolicy controls overlapping executions of the same job.
type ConcurrencyPolicy string

const (
	// ConcurrencyAllow permits unlimited overlapping executions.
	ConcurrencyAllow ConcurrencyPolicy = "allow"
	// ConcurrencyForbid skips a new trigger while a previous execution is
	// still running.
	ConcurrencyForbid ConcurrencyPolicy = "forbid"
	// ConcurrencyReplace cancels the currently running execution (its context
	// is cancelled) and starts the new trigger immediately.
	ConcurrencyReplace ConcurrencyPolicy = "replace"
)

// MisfirePolicy controls how a recovery pass that accumulated multiple
// outstanding trigger windows handles the backlog. A Tick window containing
// exactly one canonical slot is always treated as the normal live trigger and
// dispatched regardless of the misfire policy (this is the steady-state tick).
// A window with several slots means the scheduler was down or partitioned and
// the policy decides the generated catch-up instances.
type MisfirePolicy string

const (
	// MisfireSkipAll discards the whole recovery backlog and advances the
	// watermark to the latest missed slot.
	MisfireSkipAll MisfirePolicy = "skip_all"
	// MisfireFireOnceNow fires exactly one instance for the latest missed
	// slot of the recovery batch, then advances the watermark to it.
	MisfireFireOnceNow MisfirePolicy = "fire_once_now"
	// MisfireCatchUpAllWithLimit drains the backlog oldest-first. When the
	// batch fits CatchUpLimit every slot is dispatched in one Tick; otherwise
	// the oldest CatchUpLimit slots are dispatched and the watermark stops at
	// the last of that batch, so subsequent Tick calls continue draining.
	// This eventually catches up every slot while bounding each pass.
	MisfireCatchUpAllWithLimit MisfirePolicy = "catch_up_all_with_limit"
)

// DefaultCatchUpLimit is used when CatchUpAllWithLimit is selected without an
// explicit positive limit.
const DefaultCatchUpLimit = 32

// DefaultLeaseTTL is the default slot lease lifetime.
const DefaultLeaseTTL = 30 * time.Second

// Job is a persisted scheduling definition plus engine-maintained runtime
// state.
type Job struct {
	ID           string            `json:"id"`
	Name         string            `json:"name,omitempty"`
	CronExpr     string            `json:"cron_expr"`
	Timezone     string            `json:"timezone,omitempty"`
	Concurrency  ConcurrencyPolicy `json:"concurrency"`
	Misfire      MisfirePolicy     `json:"misfire"`
	CatchUpLimit int               `json:"catch_up_limit,omitempty"`
	Enabled      bool              `json:"enabled"`
	CreatedAt    time.Time         `json:"created_at"`
	UpdatedAt    time.Time         `json:"updated_at"`
	State        JobState          `json:"state"`
}

// JobState is the runtime watermark used for misfire windowing.
type JobState struct {
	// Watermark is the canonical instant of the latest slot that has been
	// planned. Slots strictly after Watermark are considered on the next pass.
	Watermark time.Time `json:"watermark,omitempty"`
}

// Validate checks the job definition and normalises empty policy fields to
// their safe defaults (Allow + SkipAll).
func (j *Job) Validate() error {
	if strings.TrimSpace(j.ID) == "" {
		return errors.New("sched: job id is required")
	}
	if strings.TrimSpace(j.CronExpr) == "" {
		return fmt.Errorf("sched: job %s: cron expression is required", j.ID)
	}
	if _, err := cron.Parse(j.CronExpr); err != nil {
		return fmt.Errorf("sched: job %s: %w", j.ID, err)
	}
	if j.Timezone != "" {
		if _, err := time.LoadLocation(j.Timezone); err != nil {
			return fmt.Errorf("sched: job %s: invalid IANA timezone %q: %w", j.ID, j.Timezone, err)
		}
	}
	switch j.Concurrency {
	case "", ConcurrencyAllow, ConcurrencyForbid, ConcurrencyReplace:
	default:
		return fmt.Errorf("sched: job %s: unknown concurrency policy %q", j.ID, j.Concurrency)
	}
	switch j.Misfire {
	case "", MisfireSkipAll, MisfireFireOnceNow, MisfireCatchUpAllWithLimit:
	default:
		return fmt.Errorf("sched: job %s: unknown misfire policy %q", j.ID, j.Misfire)
	}
	if j.Misfire == MisfireCatchUpAllWithLimit && j.CatchUpLimit < 0 {
		return fmt.Errorf("sched: job %s: catch-up limit must be non-negative", j.ID)
	}
	return nil
}

// Normalize applies defaults in place.
func (j *Job) Normalize() {
	if j.Concurrency == "" {
		j.Concurrency = ConcurrencyAllow
	}
	if j.Misfire == "" {
		j.Misfire = MisfireSkipAll
	}
	if j.Misfire == MisfireCatchUpAllWithLimit && j.CatchUpLimit == 0 {
		j.CatchUpLimit = DefaultCatchUpLimit
	}
}

// Location returns the job's IANA location, defaulting to UTC.
func (j *Job) Location() (*time.Location, error) {
	if j.Timezone == "" {
		return time.UTC, nil
	}
	return time.LoadLocation(j.Timezone)
}

// Clone returns a shallow-but-safe copy of the job (all fields are value
// types except none).
func (j *Job) Clone() *Job {
	if j == nil {
		return nil
	}
	clone := *j
	clone.State = j.State
	return &clone
}

// Clock is the time source used by the engine. Production uses SystemClock;
// tests inject VirtualClock.
type Clock interface {
	Now() time.Time
}

// SystemClock reads the wall clock.
type SystemClock struct{}

// Now returns the current local-ish time as time.Now (the engine compares
// instants, so the location is irrelevant).
func (SystemClock) Now() time.Time { return time.Now() }

// VirtualClock is a manually controlled clock safe for concurrent use.
type VirtualClock struct {
	mu  sync.Mutex
	now time.Time
}

// NewVirtualClock creates a virtual clock starting at start. A zero start is
// replaced with 2026-01-01T00:00:00Z.
func NewVirtualClock(start time.Time) *VirtualClock {
	if start.IsZero() {
		start = time.Date(2026, 1, 1, 0, 0, 0, 0, time.UTC)
	}
	return &VirtualClock{now: start}
}

// Now returns the current virtual time.
func (c *VirtualClock) Now() time.Time {
	c.mu.Lock()
	defer c.mu.Unlock()
	return c.now
}

// Advance moves the clock forward by d and returns the new time. Negative
// durations move it backwards (useful for tests).
func (c *VirtualClock) Advance(d time.Duration) time.Time {
	c.mu.Lock()
	defer c.mu.Unlock()
	c.now = c.now.Add(d)
	return c.now
}

// Set sets the clock to t and returns t.
func (c *VirtualClock) Set(t time.Time) time.Time {
	c.mu.Lock()
	defer c.mu.Unlock()
	c.now = t
	return c.now
}
