package sched

import (
	"context"
	"sync"
)

// activeRun tracks one in-flight handler invocation.
type activeRun struct {
	id     uint64
	key    SlotKey
	ctx    context.Context
	cancel context.CancelFunc
}

// activeRegistry enforces per-job concurrency policies inside one scheduler
// process. Multiple replicas coordinate slot uniqueness through LeaseStore;
// this registry enforces Allow/Forbid/Replace for overlapping invocations of
// the same job within a replica.
type activeRegistry struct {
	mu   sync.Mutex
	runs map[string]map[uint64]*activeRun
	next uint64
}

func newActiveRegistry() *activeRegistry {
	return &activeRegistry{runs: make(map[string]map[uint64]*activeRun)}
}

// begin registers a new run according to policy. For Forbid it returns
// allowed=false when the job already has an active run. For Replace it
// cancels every active run of the job before registering the new one.
func (r *activeRegistry) begin(jobID string, key SlotKey, policy ConcurrencyPolicy, parent context.Context) (*activeRun, bool) {
	r.mu.Lock()
	defer r.mu.Unlock()

	byJob := r.runs[jobID]
	switch policy {
	case ConcurrencyForbid:
		if len(byJob) > 0 {
			return nil, false
		}
	case ConcurrencyReplace:
		for _, old := range byJob {
			old.cancel()
		}
	case ConcurrencyAllow, "":
		// Unlimited overlapping executions.
	}

	r.next++
	ctx, cancel := context.WithCancel(context.WithoutCancel(parent))
	run := &activeRun{id: r.next, key: key, ctx: ctx, cancel: cancel}
	if byJob == nil {
		byJob = make(map[uint64]*activeRun)
		r.runs[jobID] = byJob
	}
	byJob[run.id] = run
	return run, true
}

// end removes a finished run.
func (r *activeRegistry) end(jobID string, id uint64) {
	r.mu.Lock()
	defer r.mu.Unlock()
	byJob := r.runs[jobID]
	if byJob == nil {
		return
	}
	delete(byJob, id)
	if len(byJob) == 0 {
		delete(r.runs, jobID)
	}
}

// activeCount returns the number of in-flight runs for jobID.
func (r *activeRegistry) activeCount(jobID string) int {
	r.mu.Lock()
	defer r.mu.Unlock()
	return len(r.runs[jobID])
}

// cancelAll cancels every active run (scheduler shutdown).
func (r *activeRegistry) cancelAll() {
	r.mu.Lock()
	defer r.mu.Unlock()
	for _, byJob := range r.runs {
		for _, run := range byJob {
			run.cancel()
		}
	}
}
