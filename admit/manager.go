// Package admit implements the preemption and swap-out admission layer on top
// of the buddy allocator.
//
// A Manager admits inference requests to a simulated multi-tenant GPU pool.
// When a request cannot get a contiguous buddy block because of exhaustion or
// external fragmentation, the planner enumerates every aligned order-k slot
// that could become satisfiable and computes the minimum-cardinality set of
// lower-priority running jobs occupying it. Plans are validated against a
// deep clone of the allocator and against the bounded host swap quota pool.
// The cheapest feasible plan (tenant priority and already-run cost break
// ties) is executed atomically: victims are reserved in host memory, their
// GPU blocks are freed and coalesced, the newcomer is allocated, and the
// victims are recorded as swapped.
//
// Swapped jobs are restored by ReclaimAt (also triggered after job
// completion) in anti-starvation aging order: effective priority grows with
// waiting time. The package uses only the Go standard library and all
// exported methods are safe for concurrent use.
package admit

import (
	"context"
	"errors"
	"fmt"
	"sort"
	"sync"
	"time"

	"prescreen.local/ps-d6cc08b3c6/buddy"
)

// Sentinel errors. Use errors.Is to classify admission failures.
var (
	ErrInvalidConfig     = errors.New("admit: invalid manager configuration")
	ErrUnknownJob        = errors.New("admit: unknown job id")
	ErrJobExists         = errors.New("admit: job id already exists")
	ErrJobNotRunning     = errors.New("admit: job is not resident on the GPU")
	ErrAdmissionRejected = errors.New("admit: request cannot be admitted")
	ErrSwapPoolFull      = errors.New("admit: host swap pool capacity exhausted")
	ErrTenantQuota       = errors.New("admit: tenant host swap quota exceeded")
)

// JobState is the lifecycle state of an admitted request.
type JobState int

const (
	// StateRunning means the job holds a GPU buddy block.
	StateRunning JobState = iota
	// StateSwapped means the job is suspended and staged in the host pool.
	StateSwapped
	// StateFinished means the job completed and released its GPU block.
	StateFinished
)

// String returns a human-readable state name.
func (s JobState) String() string {
	switch s {
	case StateRunning:
		return "running"
	case StateSwapped:
		return "swapped"
	case StateFinished:
		return "finished"
	default:
		return "unknown"
	}
}

// EventType classifies entries in the manager event log.
type EventType string

const (
	EvtAdmitted  EventType = "admitted"
	EvtSwapOut   EventType = "swap_out"
	EvtRestored  EventType = "restored"
	EvtCompleted EventType = "completed"
	EvtRejected  EventType = "rejected"
)

// Tenant describes a scheduling tenant. Priority is the tenant urgency
// (larger wins); HostQuotaBytes optionally bounds its host swap staging.
type Tenant struct {
	ID             string
	Priority       int
	HostQuotaBytes uint64
}

// Request is an incoming inference request. MemBytes is the contiguous GPU
// requirement and is rounded up to a buddy order. Priority is the tenant
// priority (larger = more urgent). RunCost is the already-incurred compute
// cost of the request at admission; for long-running jobs use AccrueRunCost
// so victim ranking reflects sunk work.
type Request struct {
	ID       string
	TenantID string
	Priority int
	MemBytes uint64
	RunCost  uint64
}

// Job is the runtime record of one admitted request. Instances returned by
// the manager are value snapshots; use GetJob/ListJobs for current state.
type Job struct {
	ID           string
	TenantID     string
	Priority     int
	MemBytes     uint64
	BlockSize    uint64
	Order        int
	Addr         uint64
	RunCost      uint64
	State        JobState
	PreemptCount int
	CreatedAt    time.Time
	SwappedAt    time.Time
	RestoredAt   time.Time
	SwapBytes    uint64
}

// Event is one auditable lifecycle transition.
type Event struct {
	Seq       uint64
	Type      EventType
	Time      time.Time
	JobID     string
	TenantID  string
	Priority  int
	Addr      uint64
	Order     int
	Bytes     uint64
	Reason    string
	VictimIDs []string
}

// Config configures a Manager.
type Config struct {
	// GpuTotalBytes is the managed buddy pool size (power of two).
	GpuTotalBytes uint64
	// GpuMinBlockBytes is the buddy leaf size (power of two).
	GpuMinBlockBytes uint64
	// HostSwapCapacity bounds total host staging bytes. Zero means
	// effectively unlimited.
	HostSwapCapacity uint64
	// AgingInterval is the waiting time that adds one priority unit during
	// swap-in scheduling. Defaults to one second.
	AgingInterval time.Duration
	// Clock is injectable for deterministic tests; defaults to time.Now.
	Clock func() time.Time
}

// Manager coordinates the buddy pool, host swap quota pool, tenant
// metadata, job registry, preemption planning and aging recovery.
type Manager struct {
	mu    sync.Mutex
	alloc *buddy.Allocator
	host  *hostPool
	cfg   Config
	now   func() time.Time

	tenants  map[string]Tenant
	jobs     map[string]*Job
	events   []Event
	eventSeq uint64

	admitted       uint64
	preemptVictims uint64
	swapOuts       uint64
	swapIns        uint64
	rejections     uint64
}

// NewManager builds a manager and its underlying buddy allocator.
func NewManager(cfg Config) (*Manager, error) {
	if cfg.GpuTotalBytes == 0 || cfg.GpuMinBlockBytes == 0 {
		return nil, fmt.Errorf("%w: GpuTotalBytes and GpuMinBlockBytes must be positive", ErrInvalidConfig)
	}
	alloc, err := buddy.New(cfg.GpuTotalBytes, cfg.GpuMinBlockBytes)
	if err != nil {
		return nil, err
	}
	hostCapacity := cfg.HostSwapCapacity
	if hostCapacity == 0 {
		hostCapacity = ^uint64(0)
	}
	if cfg.AgingInterval <= 0 {
		cfg.AgingInterval = time.Second
	}
	clock := cfg.Clock
	if clock == nil {
		clock = time.Now
	}
	return &Manager{
		alloc:   alloc,
		host:    newHostPool(hostCapacity),
		cfg:     cfg,
		now:     clock,
		tenants: make(map[string]Tenant),
		jobs:    make(map[string]*Job),
	}, nil
}

// RegisterTenant records tenant priority and optional host quota.
func (m *Manager) RegisterTenant(t Tenant) {
	m.mu.Lock()
	defer m.mu.Unlock()
	m.tenants[t.ID] = t
}

// SetTenantQuota updates the host swap quota of a tenant. A zero quota
// means no per-tenant limit.
func (m *Manager) SetTenantQuota(tenantID string, quotaBytes uint64) {
	m.mu.Lock()
	defer m.mu.Unlock()
	t := m.tenants[tenantID]
	t.ID = tenantID
	t.HostQuotaBytes = quotaBytes
	m.tenants[tenantID] = t
}

// TenantPriority returns the registered priority of tenantID (0 if unknown).
func (m *Manager) TenantPriority(tenantID string) int {
	m.mu.Lock()
	defer m.mu.Unlock()
	return m.tenants[tenantID].Priority
}

func (m *Manager) tenantQuotaLocked(tenantID string) uint64 {
	return m.tenants[tenantID].HostQuotaBytes
}

// Admit admits req, allocating a contiguous GPU block and returning a value
// snapshot of the resulting job. If direct allocation fails due to
// fragmentation or exhaustion, it plans and executes the minimal feasible
// preemption set and retries allocation. The whole decision-and-execute
// sequence is atomic with respect to other Manager calls. On failure no job
// is created and no victim is moved.
func (m *Manager) Admit(req Request) (Job, error) {
	m.mu.Lock()
	defer m.mu.Unlock()
	return m.admitLocked(req)
}

func (m *Manager) admitLocked(req Request) (Job, error) {
	if req.ID == "" || req.MemBytes == 0 {
		return Job{}, fmt.Errorf("%w: request ID and positive MemBytes are required", ErrInvalidConfig)
	}
	if _, exists := m.jobs[req.ID]; exists {
		return Job{}, fmt.Errorf("%w: %s", ErrJobExists, req.ID)
	}

	addr, err := m.alloc.Allocate(req.MemBytes)
	if err == nil {
		job := m.newJobLocked(req, addr)
		m.jobs[req.ID] = job
		m.admitted++
		m.appendEventLocked(EvtAdmitted, job, "direct GPU allocation", nil)
		return *job, nil
	}
	if !errors.Is(err, buddy.ErrNoContiguous) {
		return Job{}, err
	}

	plan, planErr := m.planLocked(req)
	if plan == nil {
		m.rejections++
		m.appendRejectionLocked(req, planErr)
		return Job{}, planErr
	}

	if err := m.executePlanLocked(req, plan); err != nil {
		m.rejections++
		m.appendRejectionLocked(req, err)
		return Job{}, err
	}

	addr, err = m.alloc.Allocate(req.MemBytes)
	if err != nil {
		// The plan was validated on a clone with identical state, so this is
		// unreachable in practice. Victims remain safely swapped.
		return Job{}, fmt.Errorf("admit: allocation after preemption failed: %w", err)
	}
	job := m.newJobLocked(req, addr)
	m.jobs[req.ID] = job
	m.admitted++
	m.appendEventLocked(EvtAdmitted, job,
		fmt.Sprintf("preempted %d lower-priority job(s)", len(plan.victims)),
		plan.victimIDs)
	return *job, nil
}

func (m *Manager) newJobLocked(req Request, addr uint64) *Job {
	order := buddy.OrderForSize(req.MemBytes, m.alloc.MinBlockSize())
	return &Job{
		ID:        req.ID,
		TenantID:  req.TenantID,
		Priority:  req.Priority,
		MemBytes:  req.MemBytes,
		BlockSize: m.alloc.BlockSize(order),
		Order:     order,
		Addr:      addr,
		RunCost:   req.RunCost,
		State:     StateRunning,
		CreatedAt: m.now(),
	}
}

// AccrueRunCost adds consumed compute cost to a job's ranking weight.
func (m *Manager) AccrueRunCost(jobID string, cost uint64) error {
	m.mu.Lock()
	defer m.mu.Unlock()
	job, ok := m.jobs[jobID]
	if !ok {
		return fmt.Errorf("%w: %s", ErrUnknownJob, jobID)
	}
	job.RunCost += cost
	return nil
}

// Complete marks a running job finished and releases its GPU block. It then
// runs one aging-ordered restore pass so newly freed contiguous memory is
// offered to swapped-out jobs.
func (m *Manager) Complete(jobID string) error {
	m.mu.Lock()
	defer m.mu.Unlock()
	job, ok := m.jobs[jobID]
	if !ok {
		return fmt.Errorf("%w: %s", ErrUnknownJob, jobID)
	}
	if job.State != StateRunning {
		return fmt.Errorf("%w: job %s state=%s", ErrJobNotRunning, jobID, job.State)
	}
	if err := m.alloc.Free(job.Addr); err != nil {
		return err
	}
	job.State = StateFinished
	job.Addr = 0
	m.appendEventLocked(EvtCompleted, job, "job completed and released GPU block", nil)
	m.reclaimLocked(m.now())
	return nil
}

// RestoreReport summarizes one Reclaim pass.
type RestoreReport struct {
	Restored []string
	Unable   []string
}

// Reclaim runs an aging-ordered swap-in pass using the current clock.
func (m *Manager) Reclaim() RestoreReport {
	return m.ReclaimAt(m.now())
}

// ReclaimAt runs a swap-in pass evaluated at time now. Swapped jobs are
// considered in anti-starvation aging order; each job is restored whenever a
// contiguous block of its order is currently free. Smaller jobs that fit are
// not blocked by a larger job that currently cannot fit.
func (m *Manager) ReclaimAt(now time.Time) RestoreReport {
	m.mu.Lock()
	defer m.mu.Unlock()
	return m.reclaimLocked(now)
}

func (m *Manager) reclaimLocked(now time.Time) RestoreReport {
	report := RestoreReport{}
	swapped := make([]*Job, 0)
	for _, job := range m.jobs {
		if job.State == StateSwapped {
			swapped = append(swapped, job)
		}
	}
	sort.SliceStable(swapped, func(i, j int) bool {
		left := m.agedPriorityLocked(swapped[i], now)
		right := m.agedPriorityLocked(swapped[j], now)
		if left != right {
			return left > right
		}
		if !swapped[i].SwappedAt.Equal(swapped[j].SwappedAt) {
			return swapped[i].SwappedAt.Before(swapped[j].SwappedAt)
		}
		return swapped[i].ID < swapped[j].ID
	})

	for _, job := range swapped {
		addr, err := m.alloc.Allocate(job.MemBytes)
		if err != nil {
			report.Unable = append(report.Unable, job.ID)
			continue
		}
		m.host.release(job.TenantID, job.SwapBytes)
		job.State = StateRunning
		job.Addr = addr
		job.Order = buddy.OrderForSize(job.MemBytes, m.alloc.MinBlockSize())
		job.BlockSize = m.alloc.BlockSize(job.Order)
		job.RestoredAt = now
		m.swapIns++
		report.Restored = append(report.Restored, job.ID)
		m.appendEventLocked(EvtRestored, job,
			fmt.Sprintf("aging restore at effective priority %d", m.agedPriorityLocked(job, now)), nil)
	}
	return report
}

// agedPriorityLocked returns the scheduling priority after anti-starvation
// aging: every AgingInterval of waiting adds one priority unit.
func (m *Manager) agedPriorityLocked(job *Job, now time.Time) int64 {
	wait := now.Sub(job.SwappedAt)
	if wait < 0 {
		wait = 0
	}
	boost := int64(wait / m.cfg.AgingInterval)
	return int64(job.Priority) + boost
}

// RunReclaimer periodically runs Reclaim until ctx is cancelled. It is the
// optional background driver for a long-running runtime; tests normally call
// ReclaimAt directly for determinism.
func (m *Manager) RunReclaimer(ctx context.Context, interval time.Duration) {
	if interval <= 0 {
		interval = 10 * time.Millisecond
	}
	ticker := time.NewTicker(interval)
	defer ticker.Stop()
	for {
		select {
		case <-ctx.Done():
			return
		case <-ticker.C:
			m.Reclaim()
		}
	}
}

// GetJob returns a value snapshot of jobID.
func (m *Manager) GetJob(jobID string) (Job, bool) {
	m.mu.Lock()
	defer m.mu.Unlock()
	job, ok := m.jobs[jobID]
	if !ok {
		return Job{}, false
	}
	return *job, true
}

// ListJobs returns all jobs sorted by ID.
func (m *Manager) ListJobs() []Job {
	m.mu.Lock()
	defer m.mu.Unlock()
	out := make([]Job, 0, len(m.jobs))
	for _, job := range m.jobs {
		out = append(out, *job)
	}
	sort.Slice(out, func(i, j int) bool { return out[i].ID < out[j].ID })
	return out
}

// Events returns a copy of the lifecycle event log in sequence order.
func (m *Manager) Events() []Event {
	m.mu.Lock()
	defer m.mu.Unlock()
	out := make([]Event, len(m.events))
	copy(out, m.events)
	for i := range out {
		if len(m.events[i].VictimIDs) > 0 {
			out[i].VictimIDs = append([]string(nil), m.events[i].VictimIDs...)
		}
	}
	return out
}

// ManagerStats is a snapshot of manager and resource accounting.
type ManagerStats struct {
	JobTotal            int
	Running             int
	Swapped             int
	Finished            int
	GPUAllocatedBytes   uint64
	GPUFreeBytes        uint64
	GPUExternalFragment float64
	GPULargestFreeBlock uint64
	HostCapacity        uint64
	HostUsed            uint64
	HostAvailable       uint64
	Admitted            uint64
	PreemptionVictims   uint64
	SwapOuts            uint64
	SwapIns             uint64
	Rejections          uint64
	BuddyCoalesceMerges uint64
}

// Stats returns a consistent snapshot.
func (m *Manager) Stats() ManagerStats {
	m.mu.Lock()
	defer m.mu.Unlock()
	bs := m.alloc.Stats()
	st := ManagerStats{
		GPUAllocatedBytes:   bs.AllocatedBytes,
		GPUFreeBytes:        bs.FreeBytes,
		GPUExternalFragment: bs.ExternalFragmentRatio,
		GPULargestFreeBlock: bs.LargestFreeBlockBytes,
		HostCapacity:        m.host.capacity,
		HostUsed:            m.host.used,
		HostAvailable:       m.host.available(),
		Admitted:            m.admitted,
		PreemptionVictims:   m.preemptVictims,
		SwapOuts:            m.swapOuts,
		SwapIns:             m.swapIns,
		Rejections:          m.rejections,
		BuddyCoalesceMerges: bs.CoalesceMerges,
	}
	for _, job := range m.jobs {
		st.JobTotal++
		switch job.State {
		case StateRunning:
			st.Running++
		case StateSwapped:
			st.Swapped++
		case StateFinished:
			st.Finished++
		}
	}
	return st
}

// Verify cross-checks the allocator invariants against the job registry and
// host accounting. It proves zero address overlap, no orphaned GPU blocks
// (zero leaks) and consistent swap reservations.
func (m *Manager) Verify() error {
	m.mu.Lock()
	defer m.mu.Unlock()
	return m.verifyLocked()
}

func (m *Manager) verifyLocked() error {
	if err := m.alloc.Verify(); err != nil {
		return fmt.Errorf("buddy invariant violated: %w", err)
	}
	blocks := m.alloc.Allocations()
	owned := make(map[uint64]buddy.Allocation, len(blocks))
	for _, block := range blocks {
		owned[block.Addr] = block
	}

	var hostReserved uint64
	tenantReserved := make(map[string]uint64)
	for _, job := range m.jobs {
		switch job.State {
		case StateRunning:
			block, ok := owned[job.Addr]
			if !ok {
				return fmt.Errorf("job %q is running at addr %d but allocator has no block there", job.ID, job.Addr)
			}
			if block.Order != job.Order || block.Size != job.BlockSize {
				return fmt.Errorf("job %q block mismatch: job order=%d size=%d, allocator order=%d size=%d",
					job.ID, job.Order, job.BlockSize, block.Order, block.Size)
			}
			delete(owned, job.Addr)
		case StateSwapped:
			if job.SwapBytes == 0 {
				return fmt.Errorf("swapped job %q has zero swap reservation", job.ID)
			}
			hostReserved += job.SwapBytes
			tenantReserved[job.TenantID] += job.SwapBytes
		case StateFinished:
			if job.Addr != 0 {
				return fmt.Errorf("finished job %q still references GPU addr %d", job.ID, job.Addr)
			}
		}
	}
	if len(owned) != 0 {
		addrs := make([]uint64, 0, len(owned))
		for addr := range owned {
			addrs = append(addrs, addr)
		}
		sort.Slice(addrs, func(i, j int) bool { return addrs[i] < addrs[j] })
		return fmt.Errorf("allocator has %d GPU block(s) not owned by any running job (leak): %v", len(owned), addrs)
	}
	if hostReserved != m.host.used {
		return fmt.Errorf("host accounting mismatch: swapped jobs reserve %d, pool used %d", hostReserved, m.host.used)
	}
	for tenant, bytes := range tenantReserved {
		if m.host.tenantUsed[tenant] != bytes {
			return fmt.Errorf("tenant %q host accounting mismatch: jobs %d, pool %d", tenant, bytes, m.host.tenantUsed[tenant])
		}
	}
	if m.host.used > m.host.capacity {
		return fmt.Errorf("host pool over capacity: used=%d capacity=%d", m.host.used, m.host.capacity)
	}
	for id, tenant := range m.tenants {
		if tenant.HostQuotaBytes > 0 && m.host.tenantUsed[id] > tenant.HostQuotaBytes {
			return fmt.Errorf("tenant %q exceeded host quota: used=%d quota=%d", id, m.host.tenantUsed[id], tenant.HostQuotaBytes)
		}
	}
	return nil
}

func (m *Manager) appendEventLocked(typ EventType, job *Job, reason string, victims []string) {
	m.eventSeq++
	event := Event{
		Seq:      m.eventSeq,
		Type:     typ,
		Time:     m.now(),
		JobID:    job.ID,
		TenantID: job.TenantID,
		Priority: job.Priority,
		Addr:     job.Addr,
		Order:    job.Order,
		Bytes:    job.BlockSize,
		Reason:   reason,
	}
	if len(victims) > 0 {
		event.VictimIDs = append([]string(nil), victims...)
	}
	m.events = append(m.events, event)
}

func (m *Manager) appendRejectionLocked(req Request, cause error) {
	m.eventSeq++
	m.events = append(m.events, Event{
		Seq:      m.eventSeq,
		Type:     EvtRejected,
		Time:     m.now(),
		JobID:    req.ID,
		TenantID: req.TenantID,
		Priority: req.Priority,
		Bytes:    req.MemBytes,
		Reason:   cause.Error(),
	})
}
