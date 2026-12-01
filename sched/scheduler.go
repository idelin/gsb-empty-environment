package sched

import (
	"context"
	"fmt"
	"os"
	"sync"
	"sync/atomic"
	"time"

	"prescreen.local/ps-59d261043b/cron"
)

// Config configures a Scheduler.
type Config struct {
	// Clock is the time source; nil uses SystemClock. Tests inject VirtualClock.
	Clock Clock
	// Jobs persists job definitions and watermarks (required).
	Jobs JobStore
	// Leases provides atomic (jobID, scheduledTime) slot claims (required).
	Leases LeaseStore
	// Handler executes claimed slots; nil uses a no-op handler.
	Handler Handler
	// OwnerID identifies this replica in lease records; auto-generated when empty.
	OwnerID string
	// LeaseTTL is the claim lifetime used for TTL/expiry semantics.
	LeaseTTL time.Duration
	// Gap selects the DST spring-gap policy for all schedules; zero is GapShift.
	Gap cron.GapPolicy
	// Logf, when non-nil, receives operational diagnostics.
	Logf func(format string, args ...any)
}

// SkipEvent records a planned slot that was not executed.
type SkipEvent struct {
	At     time.Time
	Reason string
	Owner  string
}

// JobReport is the outcome of one scheduling pass for one job.
type JobReport struct {
	JobID       string
	At          time.Time
	WindowStart time.Time
	SlotCount   int
	Planned     []time.Time
	Dispatched  []time.Time
	Skipped     []SkipEvent
	Watermark   time.Time
	Err         error
}

// Report is the outcome of one Tick across all enabled jobs.
type Report struct {
	At   time.Time
	Jobs []*JobReport
}

// JobStats is in-memory execution statistics for a job.
type JobStats struct {
	Invocations int64
	Failures    int64
	LastAt      time.Time
	LastErr     string
}

// Scheduler is the periodic task engine. Instances are safe for concurrent
// Tick calls; multiple Scheduler replicas may share the same JobStore and
// LeaseStore to form a competing replica group.
type Scheduler struct {
	cfg    Config
	specs  sync.Map // cache key -> *cron.Schedule
	active *activeRegistry
	runWG  sync.WaitGroup

	statsMu sync.Mutex
	stats   map[string]*JobStats

	closeOnce  sync.Once
	rootCancel context.CancelFunc
}

var ownerSeed uint64

// New creates a Scheduler from cfg and validates the required dependencies.
func New(cfg Config) (*Scheduler, error) {
	if cfg.Jobs == nil {
		return nil, fmt.Errorf("sched: Config.Jobs is required")
	}
	if cfg.Leases == nil {
		return nil, fmt.Errorf("sched: Config.Leases is required")
	}
	if cfg.Clock == nil {
		cfg.Clock = SystemClock{}
	}
	if cfg.Handler == nil {
		cfg.Handler = HandlerFunc(func(context.Context, *Job, cron.Slot) error { return nil })
	}
	if cfg.LeaseTTL <= 0 {
		cfg.LeaseTTL = DefaultLeaseTTL
	}
	if cfg.OwnerID == "" {
		seq := atomic.AddUint64(&ownerSeed, 1)
		cfg.OwnerID = fmt.Sprintf("scheduler-pid%d-%d", os.Getpid(), seq)
	}
	_, rootCancel := context.WithCancel(context.Background())
	return &Scheduler{
		cfg:        cfg,
		active:     newActiveRegistry(),
		stats:      make(map[string]*JobStats),
		rootCancel: rootCancel,
	}, nil
}

// OwnerID returns this replica's identity.
func (s *Scheduler) OwnerID() string { return s.cfg.OwnerID }

// AddJob validates, normalises and persists a job. A zero watermark is
// initialised to the current clock time so pre-existing history is never
// backfilled at registration.
func (s *Scheduler) AddJob(ctx context.Context, job *Job) error {
	if job == nil {
		return fmt.Errorf("sched: job is nil")
	}
	if err := job.Validate(); err != nil {
		return err
	}
	job.Normalize()
	now := s.cfg.Clock.Now().UTC()
	if job.CreatedAt.IsZero() {
		job.CreatedAt = now
	}
	job.UpdatedAt = now
	if job.State.Watermark.IsZero() {
		job.State.Watermark = now
	}
	return s.cfg.Jobs.SaveJob(ctx, job)
}

// RemoveJob deletes a job definition.
func (s *Scheduler) RemoveJob(ctx context.Context, id string) error {
	return s.cfg.Jobs.DeleteJob(ctx, id)
}

// GetJob loads a job from the store.
func (s *Scheduler) GetJob(ctx context.Context, id string) (*Job, error) {
	return s.cfg.Jobs.GetJob(ctx, id)
}

// ListJobs loads all jobs from the store.
func (s *Scheduler) ListJobs(ctx context.Context) ([]*Job, error) {
	return s.cfg.Jobs.ListJobs(ctx)
}

// Stats returns a copy of the execution statistics for jobID.
func (s *Scheduler) Stats(jobID string) JobStats {
	s.statsMu.Lock()
	defer s.statsMu.Unlock()
	if stats, ok := s.stats[jobID]; ok {
		return *stats
	}
	return JobStats{}
}

// WaitIdle blocks until all dispatched handler goroutines have finished, or
// ctx is cancelled.
func (s *Scheduler) WaitIdle(ctx context.Context) error {
	done := make(chan struct{})
	go func() {
		s.runWG.Wait()
		close(done)
	}()
	select {
	case <-done:
		return nil
	case <-ctx.Done():
		return ctx.Err()
	}
}

// Close cancels all running handler contexts. It does not wait for handlers;
// call WaitIdle first if a graceful drain is desired.
func (s *Scheduler) Close() {
	s.closeOnce.Do(func() {
		s.active.cancelAll()
		s.rootCancel()
	})
}

// Run executes a Tick immediately and then on every interval until ctx is
// cancelled. Per-job errors are carried in the returned reports and logged
// via Config.Logf; a store listing failure aborts the loop.
func (s *Scheduler) Run(ctx context.Context, interval time.Duration) error {
	if interval <= 0 {
		interval = time.Second
	}
	if _, err := s.Tick(ctx); err != nil {
		return err
	}
	ticker := time.NewTicker(interval)
	defer ticker.Stop()
	for {
		select {
		case <-ctx.Done():
			return ctx.Err()
		case <-ticker.C:
			if _, err := s.Tick(ctx); err != nil && s.cfg.Logf != nil {
				s.cfg.Logf("scheduler %s tick failed: %v", s.cfg.OwnerID, err)
			}
		}
	}
}

// Tick performs one scheduling pass: load jobs, compute due canonical slots
// since each job's watermark, apply the misfire policy, atomically claim the
// (jobID, scheduledTime) slot leases, enforce the concurrency policy and
// dispatch accepted slots to the handler asynchronously.
func (s *Scheduler) Tick(ctx context.Context) (*Report, error) {
	now := s.cfg.Clock.Now().UTC()
	report := &Report{At: now}

	jobs, err := s.cfg.Jobs.ListJobs(ctx)
	if err != nil {
		return report, fmt.Errorf("list jobs: %w", err)
	}
	for _, job := range jobs {
		if !job.Enabled {
			continue
		}
		report.Jobs = append(report.Jobs, s.tickJob(ctx, job, now))
	}
	return report, nil
}

func (s *Scheduler) scheduleFor(job *Job) (*cron.Schedule, error) {
	cacheKey := job.CronExpr + "\x00" + job.Timezone + "\x00" + fmt.Sprintf("%d", s.cfg.Gap)
	if cached, ok := s.specs.Load(cacheKey); ok {
		return cached.(*cron.Schedule), nil
	}
	location, err := job.Location()
	if err != nil {
		return nil, err
	}
	schedule, err := cron.NewSchedule(job.CronExpr, location, s.cfg.Gap)
	if err != nil {
		return nil, err
	}
	actual, _ := s.specs.LoadOrStore(cacheKey, schedule)
	return actual.(*cron.Schedule), nil
}

func (s *Scheduler) tickJob(ctx context.Context, job *Job, now time.Time) *JobReport {
	report := &JobReport{JobID: job.ID, At: now}
	job.Normalize()

	schedule, err := s.scheduleFor(job)
	if err != nil {
		report.Err = err
		return report
	}

	watermark := job.State.Watermark
	if watermark.IsZero() {
		watermark = now
		if updated, err := s.cfg.Jobs.AdvanceWatermark(ctx, job.ID, now); err == nil {
			watermark = updated
		}
	}
	report.WindowStart = watermark

	slots := schedule.SlotsBetween(watermark, now)
	report.SlotCount = len(slots)
	if len(slots) == 0 {
		report.Watermark = watermark
		return report
	}

	planned, newWatermark := planMisfire(job.Misfire, job.CatchUpLimit, slots)
	report.Watermark = newWatermark
	if newWatermark.After(watermark) {
		updated, err := s.cfg.Jobs.AdvanceWatermark(ctx, job.ID, newWatermark)
		if err != nil {
			report.Err = fmt.Errorf("advance watermark: %w", err)
			return report
		}
		report.Watermark = updated
	}

	for _, slot := range planned {
		key := SlotKey{JobID: job.ID, ScheduledAt: slot.At}
		lease, won, err := s.cfg.Leases.ClaimSlot(ctx, key, s.cfg.OwnerID, s.cfg.LeaseTTL, now)
		if err != nil {
			report.Skipped = append(report.Skipped, SkipEvent{At: slot.At, Reason: "claim_error: " + err.Error()})
			continue
		}
		if !won {
			reason := "lease_active"
			owner := ""
			if lease != nil {
				owner = lease.Owner
				if lease.Status == SlotCompleted {
					reason = "slot_completed"
				}
			}
			report.Skipped = append(report.Skipped, SkipEvent{At: slot.At, Reason: reason, Owner: owner})
			continue
		}

		run, allowed := s.active.begin(job.ID, key, job.Concurrency, ctx)
		if !allowed {
			if err := s.cfg.Leases.CompleteSlot(ctx, key, lease.Token); err != nil && s.cfg.Logf != nil {
				s.cfg.Logf("complete suppressed slot %s: %v", key, err)
			}
			report.Skipped = append(report.Skipped, SkipEvent{
				At:     slot.At,
				Reason: "concurrency_" + string(job.Concurrency),
				Owner:  s.cfg.OwnerID,
			})
			continue
		}

		report.Planned = append(report.Planned, slot.At)
		report.Dispatched = append(report.Dispatched, slot.At)
		s.runWG.Add(1)
		go s.execute(job, slot, lease.Token, run)
	}
	return report
}

func (s *Scheduler) execute(job *Job, slot cron.Slot, token string, run *activeRun) {
	defer s.runWG.Done()
	defer s.active.end(job.ID, run.id)

	handlerErr := s.cfg.Handler.Handle(run.ctx, job, slot)

	s.statsMu.Lock()
	stats := s.stats[job.ID]
	if stats == nil {
		stats = &JobStats{}
		s.stats[job.ID] = stats
	}
	stats.Invocations++
	stats.LastAt = s.cfg.Clock.Now().UTC()
	if handlerErr != nil {
		stats.Failures++
		stats.LastErr = handlerErr.Error()
	} else {
		stats.LastErr = ""
	}
	s.statsMu.Unlock()

	if err := s.cfg.Leases.CompleteSlot(context.Background(), run.key, token); err != nil && s.cfg.Logf != nil {
		s.cfg.Logf("complete slot %s: %v", run.key, err)
	}
}
