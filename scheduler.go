package gang

import (
	"errors"
	"fmt"
	"math"
	"sort"
	"sync"
	"time"
)

const defaultMaxPreemptionVictims = 20

// Config controls the scheduler's preemption budget and backfill policy.
type Config struct {
	// MaxPreemptionCostBudget is in GPU-hours since the victim's last
	// checkpoint. A victim set is admissible only when its total sink cost is
	// less than or equal to this value.
	MaxPreemptionCostBudget float64 `json:"max_preemption_cost_budget"`
	// DisablePreemption turns priority preemption off without disabling
	// reservation-based backfill.
	DisablePreemption bool `json:"disable_preemption,omitempty"`
	// MaxBackfillGPUs limits the size of a job admitted behind a reservation.
	// Zero means no GPU-count limit.
	MaxBackfillGPUs int `json:"max_backfill_gpus,omitempty"`
	// MaxBackfillRuntimeHours limits runtime of a job admitted behind a
	// reservation. Zero means no runtime limit; a positive value requires the
	// job to declare a positive RuntimeHours.
	MaxBackfillRuntimeHours float64 `json:"max_backfill_runtime_hours,omitempty"`
	// DisableBackfill blocks all jobs behind an active reservation.
	DisableBackfill bool `json:"disable_backfill,omitempty"`
	// MaxPreemptionVictims caps victim-combination enumeration. Zero uses the
	// default of 20.
	MaxPreemptionVictims int `json:"max_preemption_victims,omitempty"`
}

// SchedulerConfig is kept as an alias for callers that prefer an explicit name.
type SchedulerConfig = Config

// DefaultConfig is a conservative configuration: preemption is enabled, but
// no sunk cost may be spent until a budget is supplied.
func DefaultConfig() Config {
	return Config{
		MaxPreemptionCostBudget: 0,
		MaxPreemptionVictims:    defaultMaxPreemptionVictims,
	}
}

// Option configures a Scheduler.
type Option func(*Config) error

// WithConfig replaces the current configuration.
func WithConfig(cfg Config) Option {
	return func(current *Config) error {
		*current = cfg
		return nil
	}
}

// WithPreemptionBudget sets the checkpoint-loss budget in GPU-hours.
func WithPreemptionBudget(gpuHours float64) Option {
	return func(cfg *Config) error {
		if math.IsNaN(gpuHours) || gpuHours < 0 {
			return fmt.Errorf("gang: preemption budget must be a non-negative number")
		}
		cfg.MaxPreemptionCostBudget = gpuHours
		return nil
	}
}

// WithoutPreemption disables priority preemption.
func WithoutPreemption() Option {
	return func(cfg *Config) error {
		cfg.DisablePreemption = true
		return nil
	}
}

// WithBackfillLimits admits only short jobs behind an active reservation. A
// zero limit disables that specific check.
func WithBackfillLimits(maxGPUs int, maxRuntimeHours float64) Option {
	return func(cfg *Config) error {
		if maxGPUs < 0 || math.IsNaN(maxRuntimeHours) || maxRuntimeHours < 0 {
			return fmt.Errorf("gang: invalid backfill limits")
		}
		cfg.MaxBackfillGPUs = maxGPUs
		cfg.MaxBackfillRuntimeHours = maxRuntimeHours
		return nil
	}
}

// WithoutBackfill blocks all backfill while a reservation is active.
func WithoutBackfill() Option {
	return func(cfg *Config) error {
		cfg.DisableBackfill = true
		return nil
	}
}

// WithMaxPreemptionVictims caps victim-combination enumeration.
func WithMaxPreemptionVictims(count int) Option {
	return func(cfg *Config) error {
		if count < 0 {
			return fmt.Errorf("gang: max preemption victims must not be negative")
		}
		cfg.MaxPreemptionVictims = count
		return nil
	}
}

// DecisionAction describes what happened to one pending job in a scheduling
// pass.
type DecisionAction string

const (
	DecisionScheduled      DecisionAction = "SCHEDULED"
	DecisionPreempted      DecisionAction = "PREEMPTED_AND_SCHEDULED"
	DecisionWaiting        DecisionAction = "WAITING"
	DecisionBackfilled     DecisionAction = "BACKFILLED"
	DecisionBackfillDenied DecisionAction = "BACKFILL_DENIED"
	DecisionSkipped        DecisionAction = "SKIPPED"
)

// Decision is one scheduler action or refusal.
type Decision struct {
	JobID                 string
	Action                DecisionAction
	Allocation            *Allocation
	Victims               []string
	PreemptionCost        float64
	MinimumPreemptionCost float64
	PreemptionBudget      float64
	Reservation           *Reservation
	ReservedGPUs          []string
	Reason                string
	Error                 error
}

// ScheduleReport is returned by Schedule.
type ScheduleReport struct {
	Decisions   []Decision
	Running     int
	Pending     int
	Preempted   int
	GeneratedAt time.Time
}

// Reservation is the head-of-line anti-starvation footprint. It pins currently
// free GPUs that belong to the waiting gang's eventual placement. Backfill is
// allowed only on capacity outside this footprint and still must be short if a
// backfill limit is configured.
type Reservation struct {
	JobID       string
	Priority    int
	GPUIDs      []string
	NodeIDs     []string
	RackIDs     []string
	CreatedAt   time.Time
	RefreshedAt time.Time
}

// Len returns the number of currently free pinned GPUs.
func (r Reservation) Len() int {
	return len(r.GPUIDs)
}

type jobRecord struct {
	job         Job
	status      JobStatus
	allocation  *Allocation
	sequence    uint64
	preemptedBy string
}

// JobInfo is an immutable scheduler snapshot for one job.
type JobInfo struct {
	Job         Job
	Status      JobStatus
	Allocation  *Allocation
	PreemptedBy string
}

// Scheduler is a concurrency-safe in-memory Gang scheduler. It owns assignment
// state; callers can use PlanGang for stateless placement checks.
type Scheduler struct {
	mu           sync.Mutex
	topology     *Topology
	config       Config
	jobs         map[string]*jobRecord
	nextSequence uint64
	reservations map[string]Reservation
	now          func() time.Time
}

// NewScheduler constructs a scheduler. The topology is normalized in place.
func NewScheduler(topology *Topology, options ...Option) (*Scheduler, error) {
	if err := topology.ensureCompiled(); err != nil {
		return nil, err
	}
	cfg := DefaultConfig()
	for _, option := range options {
		if option != nil {
			if err := option(&cfg); err != nil {
				return nil, err
			}
		}
	}
	if err := validateConfig(cfg); err != nil {
		return nil, err
	}
	if cfg.MaxPreemptionVictims == 0 {
		cfg.MaxPreemptionVictims = defaultMaxPreemptionVictims
	}
	return &Scheduler{
		topology:     topology,
		config:       cfg,
		jobs:         make(map[string]*jobRecord),
		reservations: make(map[string]Reservation),
		now:          time.Now,
	}, nil
}

// NewSchedulerWithConfig is a convenience constructor for a Config value.
func NewSchedulerWithConfig(topology *Topology, cfg Config) (*Scheduler, error) {
	return NewScheduler(topology, WithConfig(cfg))
}

// Submit adds a pending job. Submission is idempotent-unsafe by design:
// duplicate IDs are rejected so a partial resubmission cannot create orphan
// ranks under the same gang identity.
func (s *Scheduler) Submit(job Job) error {
	if err := job.Validate(); err != nil {
		return err
	}
	s.mu.Lock()
	defer s.mu.Unlock()
	if _, exists := s.jobs[job.ID]; exists {
		return fmt.Errorf("%w: %q", ErrDuplicateJob, job.ID)
	}
	s.nextSequence++
	s.jobs[job.ID] = &jobRecord{
		job:      job,
		status:   JobPending,
		sequence: s.nextSequence,
	}
	return nil
}

// AddJob is an alias for Submit.
func (s *Scheduler) AddJob(job Job) error {
	return s.Submit(job)
}

// Schedule performs one complete scheduling pass. It first tries the
// highest-priority pending gang, then admits only safe backfill behind a
// reservation if that gang cannot run.
func (s *Scheduler) Schedule() ScheduleReport {
	s.mu.Lock()
	defer s.mu.Unlock()
	return s.scheduleLocked(s.config.MaxPreemptionCostBudget)
}

// ScheduleWithBudget performs one scheduling pass with a temporary budget.
func (s *Scheduler) ScheduleWithBudget(gpuHours float64) ScheduleReport {
	s.mu.Lock()
	defer s.mu.Unlock()
	if math.IsNaN(gpuHours) || gpuHours < 0 {
		gpuHours = 0
	}
	return s.scheduleLocked(gpuHours)
}

// RunOnce is an alias for Schedule.
func (s *Scheduler) RunOnce() ScheduleReport {
	return s.Schedule()
}

func (s *Scheduler) scheduleLocked(budget float64) ScheduleReport {
	report := ScheduleReport{GeneratedAt: s.now()}
	pending := s.sortedPendingLocked()
	if len(pending) == 0 {
		report.Running, report.Pending = s.countsLocked()
		return report
	}

	// Only the current head-of-line job owns a reservation. A newly submitted
	// higher-priority job immediately supersedes stale lower reservations.
	s.pruneReservationsLocked(pending[0].job.ID)

	for len(pending) > 0 {
		head := pending[0]
		if head.status != JobPending {
			pending = pending[1:]
			continue
		}
		decision, ok := s.tryScheduleLocked(head, budget, !s.config.DisablePreemption, false)
		if ok {
			delete(s.reservations, head.job.ID)
			report.Decisions = append(report.Decisions, decision)
			pending = pending[1:]
			if decision.Action == DecisionPreempted {
				report.Preempted += len(decision.Victims)
			}
			continue
		}

		reservation := s.ensureReservationLocked(head)
		decision.Action = DecisionWaiting
		decision.PreemptionBudget = budget
		decision.Reservation = &reservation
		decision.ReservedGPUs = append([]string(nil), reservation.GPUIDs...)
		if decision.Error == nil {
			decision.Error = ErrInsufficientResources
		}
		decision.Reason = waitingReason(decision, budget)
		report.Decisions = append(report.Decisions, decision)

		for _, backfill := range pending[1:] {
			if backfill.status != JobPending {
				continue
			}
			if !s.backfillAllowedLocked(backfill.job, head.job) {
				report.Decisions = append(report.Decisions, Decision{
					JobID:  backfill.job.ID,
					Action: DecisionBackfillDenied,
					Reason: "job does not satisfy the configured short-backfill limits",
				})
				continue
			}
			bfDecision, bfOK := s.tryScheduleLocked(backfill, budget, false, true)
			if bfOK {
				bfDecision.Action = DecisionBackfilled
				report.Decisions = append(report.Decisions, bfDecision)
			} else {
				report.Decisions = append(report.Decisions, Decision{
					JobID:                 backfill.job.ID,
					Action:                DecisionSkipped,
					PreemptionBudget:      budget,
					MinimumPreemptionCost: bfDecision.MinimumPreemptionCost,
					Reason:                "backfill cannot run outside the head-of-line reservation",
					Error:                 bfDecision.Error,
				})
			}
		}
		break
	}

	report.Running, report.Pending = s.countsLocked()
	return report
}

func waitingReason(decision Decision, budget float64) string {
	if errors.Is(decision.Error, ErrPreemptionBudgetExceeded) {
		return fmt.Sprintf(
			"minimum feasible victim sink cost %.3f GPU-hours exceeds budget %.3f; head-of-line reservation active",
			decision.MinimumPreemptionCost, budget,
		)
	}
	if decision.Error != nil {
		return fmt.Sprintf("%v; head-of-line reservation active", decision.Error)
	}
	return "head-of-line reservation active"
}

func validateConfig(cfg Config) error {
	if math.IsNaN(cfg.MaxPreemptionCostBudget) || cfg.MaxPreemptionCostBudget < 0 {
		return fmt.Errorf("gang: preemption budget must be a non-negative number")
	}
	if cfg.MaxBackfillGPUs < 0 {
		return fmt.Errorf("gang: max backfill GPUs must not be negative")
	}
	if math.IsNaN(cfg.MaxBackfillRuntimeHours) || cfg.MaxBackfillRuntimeHours < 0 {
		return fmt.Errorf("gang: max backfill runtime must be a non-negative number")
	}
	if cfg.MaxPreemptionVictims < 0 {
		return fmt.Errorf("gang: max preemption victims must not be negative")
	}
	return nil
}

func (s *Scheduler) tryScheduleLocked(
	target *jobRecord,
	budget float64,
	allowPreemption bool,
	backfill bool,
) (Decision, bool) {
	decision := Decision{JobID: target.job.ID, PreemptionBudget: budget}
	occupancy := s.occupancyLocked()
	reservations := s.reservationOwnersLocked()

	if allocation, err := PlanGangWithReservations(s.topology, target.job, occupancy, reservations); err == nil {
		s.commitLocked(target, allocation, nil)
		decision.Action = DecisionScheduled
		if backfill {
			decision.Action = DecisionBackfilled
			decision.Reason = "safe backfill outside the head-of-line reservation footprint"
		}
		decision.Allocation = cloneAllocation(allocation)
		return decision, true
	} else {
		decision.Error = err
		decision.Reason = err.Error()
	}

	if !allowPreemption {
		return decision, false
	}
	candidate, minCost := s.selectPreemptionLocked(target, budget, occupancy, reservations)
	if candidate != nil {
		removed := make(map[string]struct{}, len(candidate.victims))
		for _, victim := range candidate.victims {
			removed[victim.job.ID] = struct{}{}
		}
		s.commitLocked(target, candidate.allocation, candidate.victims)
		decision.Action = DecisionPreempted
		decision.Allocation = cloneAllocation(candidate.allocation)
		decision.Victims = sortedJobIDs(candidate.victims)
		decision.PreemptionCost = candidate.cost
		decision.MinimumPreemptionCost = candidate.cost
		decision.Reason = fmt.Sprintf(
			"evicted %d whole lower-priority job(s) within the %.3f GPU-hour budget",
			len(removed), budget,
		)
		decision.Error = nil
		return decision, true
	}

	decision.MinimumPreemptionCost = minCost
	if !math.IsInf(minCost, 1) && minCost > budget+1e-9 {
		decision.Error = &PlacementError{
			Code:  ErrPreemptionBudgetExceeded,
			JobID: target.job.ID,
			Detail: fmt.Sprintf(
				"minimum whole-job victim cost %.3f GPU-hours exceeds budget %.3f",
				minCost, budget,
			),
		}
	} else if decision.Error == nil {
		decision.Error = ErrNoFeasiblePreemption
	}
	return decision, false
}

func (s *Scheduler) commitLocked(target *jobRecord, allocation *Allocation, victims []*jobRecord) {
	for _, victim := range victims {
		victim.status = JobPreempted
		victim.allocation = nil
		victim.preemptedBy = target.job.ID
		delete(s.reservations, victim.job.ID)
	}
	target.status = JobRunning
	target.allocation = cloneAllocation(allocation)
	target.preemptedBy = ""
	delete(s.reservations, target.job.ID)
}

func cloneAllocation(allocation *Allocation) *Allocation {
	if allocation == nil {
		return nil
	}
	out := *allocation
	out.GPUIDs = append([]string(nil), allocation.GPUIDs...)
	out.NodeIDs = append([]string(nil), allocation.NodeIDs...)
	out.RackIDs = append([]string(nil), allocation.RackIDs...)
	out.Workers = make([]WorkerPlacement, len(allocation.Workers))
	for i, worker := range allocation.Workers {
		out.Workers[i] = worker
		out.Workers[i].GPUIDs = append([]string(nil), worker.GPUIDs...)
		out.Workers[i].NUMAIDs = append([]string(nil), worker.NUMAIDs...)
		out.Workers[i].IslandIDs = append([]string(nil), worker.IslandIDs...)
	}
	return &out
}

func sortedJobIDs(jobs []*jobRecord) []string {
	ids := make([]string, 0, len(jobs))
	for _, job := range jobs {
		ids = append(ids, job.job.ID)
	}
	sort.Strings(ids)
	return ids
}

func (s *Scheduler) occupancyLocked() map[string]string {
	occupancy := make(map[string]string)
	for _, record := range s.jobs {
		if record.status != JobRunning || record.allocation == nil {
			continue
		}
		for _, gpuID := range record.allocation.GPUIDs {
			occupancy[gpuID] = record.job.ID
		}
	}
	return occupancy
}

func (s *Scheduler) reservationOwnersLocked() map[string]string {
	owners := make(map[string]string)
	for jobID, reservation := range s.reservations {
		for _, gpuID := range reservation.GPUIDs {
			owners[gpuID] = jobID
		}
	}
	return owners
}

func (s *Scheduler) sortedPendingLocked() []*jobRecord {
	var pending []*jobRecord
	for _, record := range s.jobs {
		if record.status == JobPending {
			pending = append(pending, record)
		}
	}
	sort.Slice(pending, func(i, j int) bool {
		if pending[i].job.Priority != pending[j].job.Priority {
			return pending[i].job.Priority > pending[j].job.Priority
		}
		return pending[i].sequence < pending[j].sequence
	})
	return pending
}

func (s *Scheduler) pruneReservationsLocked(headJobID string) {
	for jobID := range s.reservations {
		if jobID != headJobID {
			delete(s.reservations, jobID)
		}
	}
}

func (s *Scheduler) ensureReservationLocked(head *jobRecord) Reservation {
	now := s.now()
	existing, hadExisting := s.reservations[head.job.ID]

	// Lower-priority running jobs are treated as future capacity: they are the
	// jobs that may finish or be preempted. Higher/equal jobs are not.
	virtualOccupancy := make(map[string]string)
	for _, record := range s.jobs {
		if record.status != JobRunning || record.allocation == nil {
			continue
		}
		if record.job.ID != head.job.ID && record.job.Priority < head.job.Priority {
			continue
		}
		for _, gpuID := range record.allocation.GPUIDs {
			virtualOccupancy[gpuID] = record.job.ID
		}
	}

	actualOccupancy := s.occupancyLocked()
	reservation := Reservation{
		JobID:       head.job.ID,
		Priority:    head.job.Priority,
		CreatedAt:   now,
		RefreshedAt: now,
	}
	if hadExisting {
		reservation.CreatedAt = existing.CreatedAt
	}

	plan, err := PlanGang(s.topology, head.job, virtualOccupancy)
	if err == nil && plan != nil {
		nodeSet := make(map[string]struct{})
		rackSet := make(map[string]struct{})
		for _, gpuID := range plan.GPUIDs {
			gpu := s.topology.gpuByID[gpuID]
			if gpu == nil {
				continue
			}
			nodeSet[gpu.NodeID] = struct{}{}
			rackSet[gpu.RackID] = struct{}{}
			if actualOccupancy[gpuID] == "" {
				reservation.GPUIDs = append(reservation.GPUIDs, gpuID)
			}
		}
		sort.Strings(reservation.GPUIDs)
		reservation.NodeIDs = sortedKeys(nodeSet)
		reservation.RackIDs = sortedKeys(rackSet)
	}
	s.reservations[head.job.ID] = reservation
	return reservation
}

func (s *Scheduler) backfillAllowedLocked(backfill, head Job) bool {
	if backfill.Priority > head.Priority {
		return false
	}
	if s.config.DisableBackfill {
		return false
	}
	if s.config.MaxBackfillGPUs > 0 && backfill.TotalGPUs > s.config.MaxBackfillGPUs {
		return false
	}
	if s.config.MaxBackfillRuntimeHours > 0 {
		if backfill.RuntimeHours <= 0 || backfill.RuntimeHours > s.config.MaxBackfillRuntimeHours {
			return false
		}
	}
	return true
}

func (s *Scheduler) countsLocked() (running, pending int) {
	for _, record := range s.jobs {
		switch record.status {
		case JobRunning:
			running++
		case JobPending:
			pending++
		}
	}
	return running, pending
}

// Complete releases a running job's whole allocation.
func (s *Scheduler) Complete(jobID string) error {
	s.mu.Lock()
	defer s.mu.Unlock()
	record, ok := s.jobs[jobID]
	if !ok {
		return fmt.Errorf("%w: %q", ErrJobNotFound, jobID)
	}
	if record.status == JobRunning {
		record.status = JobCompleted
		record.allocation = nil
		delete(s.reservations, jobID)
		return nil
	}
	return fmt.Errorf("gang: job %q is %s, not running", jobID, record.status)
}

// Cancel removes a pending, running or preempted job.
func (s *Scheduler) Cancel(jobID string) error {
	s.mu.Lock()
	defer s.mu.Unlock()
	record, ok := s.jobs[jobID]
	if !ok {
		return fmt.Errorf("%w: %q", ErrJobNotFound, jobID)
	}
	record.status = JobCancelled
	record.allocation = nil
	delete(s.reservations, jobID)
	return nil
}

// Requeue puts a preempted or cancelled job back into the pending queue.
func (s *Scheduler) Requeue(jobID string) error {
	s.mu.Lock()
	defer s.mu.Unlock()
	record, ok := s.jobs[jobID]
	if !ok {
		return fmt.Errorf("%w: %q", ErrJobNotFound, jobID)
	}
	if record.status != JobPreempted && record.status != JobCancelled {
		return fmt.Errorf("gang: job %q is %s and cannot be requeued", jobID, record.status)
	}
	s.nextSequence++
	record.status = JobPending
	record.allocation = nil
	record.preemptedBy = ""
	record.sequence = s.nextSequence
	return nil
}

// RunningJobs returns running job snapshots ordered by descending priority.
func (s *Scheduler) RunningJobs() []JobInfo {
	s.mu.Lock()
	defer s.mu.Unlock()
	var out []JobInfo
	for _, record := range s.jobs {
		if record.status == JobRunning {
			out = append(out, jobInfo(record))
		}
	}
	sortJobInfos(out)
	return out
}

// PendingJobs returns pending job snapshots in scheduling order.
func (s *Scheduler) PendingJobs() []JobInfo {
	s.mu.Lock()
	defer s.mu.Unlock()
	var out []JobInfo
	for _, record := range s.sortedPendingLocked() {
		out = append(out, jobInfo(record))
	}
	return out
}

// Job returns a snapshot for one job.
func (s *Scheduler) Job(jobID string) (JobInfo, bool) {
	s.mu.Lock()
	defer s.mu.Unlock()
	record, ok := s.jobs[jobID]
	if !ok {
		return JobInfo{}, false
	}
	return jobInfo(record), true
}

func jobInfo(record *jobRecord) JobInfo {
	return JobInfo{
		Job:         record.job,
		Status:      record.status,
		Allocation:  cloneAllocation(record.allocation),
		PreemptedBy: record.preemptedBy,
	}
}

func sortJobInfos(infos []JobInfo) {
	sort.Slice(infos, func(i, j int) bool {
		if infos[i].Job.Priority != infos[j].Job.Priority {
			return infos[i].Job.Priority > infos[j].Job.Priority
		}
		return infos[i].Job.ID < infos[j].Job.ID
	})
}

// Reservation returns the current anti-starvation footprint for a job.
func (s *Scheduler) Reservation(jobID string) (Reservation, bool) {
	s.mu.Lock()
	defer s.mu.Unlock()
	reservation, ok := s.reservations[jobID]
	if !ok {
		return Reservation{}, false
	}
	reservation.GPUIDs = append([]string(nil), reservation.GPUIDs...)
	reservation.NodeIDs = append([]string(nil), reservation.NodeIDs...)
	reservation.RackIDs = append([]string(nil), reservation.RackIDs...)
	return reservation, true
}

// Occupancy returns the current GPU-to-job assignment map.
func (s *Scheduler) Occupancy() map[string]string {
	s.mu.Lock()
	defer s.mu.Unlock()
	return s.occupancyLocked()
}

// Topology returns the scheduler's compiled topology.
func (s *Scheduler) Topology() *Topology {
	return s.topology
}

// Config returns the active configuration.
func (s *Scheduler) Config() Config {
	s.mu.Lock()
	defer s.mu.Unlock()
	return s.config
}
