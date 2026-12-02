package admit

import (
	"fmt"
	"sort"

	"prescreen.local/ps-d6cc08b3c6/buddy"
)

// victimPlan is one candidate preemption set: all running jobs whose blocks
// intersect one aligned order-k slot of the target request. Evicting exactly
// those jobs makes the whole slot free and coalesces it into an order-k (or
// larger) buddy block.
type victimPlan struct {
	slotStart   uint64
	order       int
	victims     []*Job
	victimIDs   []string
	swapBytes   uint64
	tenantBytes map[string]uint64
	cardinality int
	sumPriority int64
	sumRunCost  uint64
}

// planLocked enumerates every aligned slot of the target order and returns
// the best feasible minimal-cardinality preemption set.
//
// Correctness argument: after a successful preemption some order-k block must
// become free. That block is exactly one aligned order-k slot R; every live
// block intersecting R must belong to the evicted set. Therefore every
// feasible eviction set contains the occupant set of some slot, and evicting
// a slot's occupant set is itself sufficient (the slot coalesces). Selecting
// the smallest occupant count over feasible slots yields a globally
// minimum-cardinality set.
func (m *Manager) planLocked(req Request) (*victimPlan, error) {
	k := buddy.OrderForSize(req.MemBytes, m.alloc.MinBlockSize())
	if k > m.alloc.MaxOrder() {
		return nil, fmt.Errorf("%w: request %s needs order %d > pool max %d",
			ErrAdmissionRejected, req.ID, k, m.alloc.MaxOrder())
	}
	slotSize := m.alloc.BlockSize(k)
	total := m.alloc.TotalSize()
	numSlots := int(total / slotSize)

	// Build the slot occupancy index in O(pool leaves + covered slots).
	slots := make([][]*Job, numSlots)
	for _, job := range m.jobs {
		if job.State != StateRunning {
			continue
		}
		first := int(job.Addr / slotSize)
		// Ceiling of the exclusive end so sub-slot blocks map to their single
		// containing slot while larger blocks cover every slot they overlap.
		lastExclusive := int((job.Addr + job.BlockSize + slotSize - 1) / slotSize)
		if first < 0 {
			first = 0
		}
		if lastExclusive > numSlots {
			lastExclusive = numSlots
		}
		for idx := first; idx < lastExclusive; idx++ {
			slots[idx] = append(slots[idx], job)
		}
	}

	var candidates []*victimPlan
	priorityFeasible := 0
	var lastHostErr error

	for idx := 0; idx < numSlots; idx++ {
		occupants := slots[idx]
		slotStart := uint64(idx) * slotSize

		plan := &victimPlan{
			slotStart:   slotStart,
			order:       k,
			tenantBytes: make(map[string]uint64),
		}
		for _, job := range occupants {
			if job.Priority >= req.Priority {
				// Cannot preempt a same-priority or higher-priority tenant.
				plan = nil
				break
			}
			plan.victims = append(plan.victims, job)
			plan.swapBytes += job.BlockSize
			plan.tenantBytes[job.TenantID] += job.BlockSize
			plan.cardinality++
			plan.sumPriority += int64(job.Priority)
			plan.sumRunCost += job.RunCost
		}
		if plan == nil {
			continue
		}
		priorityFeasible++

		// Host quota feasibility (global pool plus per-tenant quota).
		hostOK := true
		for tenant, bytes := range plan.tenantBytes {
			if err := m.host.canReserve(tenant, bytes, m.tenantQuotaLocked(tenant)); err != nil {
				hostOK = false
				lastHostErr = err
				break
			}
		}
		if !hostOK {
			continue
		}

		sort.Slice(plan.victims, func(i, j int) bool {
			if plan.victims[i].Addr != plan.victims[j].Addr {
				return plan.victims[i].Addr < plan.victims[j].Addr
			}
			return plan.victims[i].ID < plan.victims[j].ID
		})
		plan.victimIDs = make([]string, len(plan.victims))
		for i, victim := range plan.victims {
			plan.victimIDs[i] = victim.ID
		}
		candidates = append(candidates, plan)
	}

	if len(candidates) == 0 {
		if priorityFeasible > 0 && lastHostErr != nil {
			// Every preemptible slot is blocked by host/tenant quota.
			return nil, lastHostErr
		}
		return nil, fmt.Errorf("%w: no set of lower-priority running jobs can free a contiguous order-%d block for %s",
			ErrAdmissionRejected, k, req.ID)
	}

	// Policy order: minimum cardinality, then priority/cost footprint.
	sort.Slice(candidates, func(i, j int) bool {
		return planIsBetter(candidates[i], candidates[j])
	})
	// Validate the preferred plan (and fall back if bookkeeping ever diverges)
	// with a dry run on a deep clone.
	for _, candidate := range candidates {
		if m.planWorksOnClone(req, candidate) {
			return candidate, nil
		}
	}
	return nil, fmt.Errorf("%w: preemption plans failed shadow validation for %s", ErrAdmissionRejected, req.ID)
}

// planWorksOnClone replays the victim frees on a clone and attempts the
// newcomer allocation. It never mutates the live allocator.
func (m *Manager) planWorksOnClone(req Request, plan *victimPlan) bool {
	clone := m.alloc.Clone()
	for _, victim := range plan.victims {
		if err := clone.Free(victim.Addr); err != nil {
			return false
		}
	}
	_, err := clone.Allocate(req.MemBytes)
	return err == nil
}

// planIsBetter implements the selection policy: minimum cardinality first
// (the explicit "minimal set" requirement), then prefer touching tenants
// with lower priority, then less sunk run cost, then less host footprint,
// with deterministic slot/ID tie-breaks.
func planIsBetter(candidate, best *victimPlan) bool {
	if candidate.cardinality != best.cardinality {
		return candidate.cardinality < best.cardinality
	}
	if candidate.sumPriority != best.sumPriority {
		return candidate.sumPriority < best.sumPriority
	}
	if candidate.sumRunCost != best.sumRunCost {
		return candidate.sumRunCost < best.sumRunCost
	}
	if candidate.swapBytes != best.swapBytes {
		return candidate.swapBytes < best.swapBytes
	}
	if candidate.slotStart != best.slotStart {
		return candidate.slotStart < best.slotStart
	}
	return stringsLess(candidate.victimIDs, best.victimIDs)
}

func stringsLess(a, b []string) bool {
	n := len(a)
	if len(b) < n {
		n = len(b)
	}
	for i := 0; i < n; i++ {
		if a[i] != b[i] {
			return a[i] < b[i]
		}
	}
	return len(a) < len(b)
}

// executePlanLocked performs the preemption: reserves host staging for each
// victim, frees its GPU block (which triggers coalescing), and marks the job
// swapped. Reservations are rolled back if an unexpected allocator error
// occurs. The caller holds m.mu.
func (m *Manager) executePlanLocked(req Request, plan *victimPlan) error {
	type reservation struct {
		tenant string
		bytes  uint64
	}
	done := make([]reservation, 0, len(plan.victims))
	now := m.now()

	rollback := func() {
		for i := len(done) - 1; i >= 0; i-- {
			m.host.release(done[i].tenant, done[i].bytes)
		}
	}

	for _, victim := range plan.victims {
		quota := m.tenantQuotaLocked(victim.TenantID)
		if err := m.host.canReserve(victim.TenantID, victim.BlockSize, quota); err != nil {
			rollback()
			return err
		}
		m.host.reserve(victim.TenantID, victim.BlockSize)
		done = append(done, reservation{tenant: victim.TenantID, bytes: victim.BlockSize})

		if err := m.alloc.Free(victim.Addr); err != nil {
			rollback()
			return fmt.Errorf("preempt %s: free GPU block: %w", victim.ID, err)
		}

		victim.State = StateSwapped
		victim.SwappedAt = now
		victim.SwapBytes = victim.BlockSize
		victim.PreemptCount++
		victim.Addr = 0
		m.preemptVictims++
		m.swapOuts++
		m.appendEventLocked(EvtSwapOut, victim,
			fmt.Sprintf("preempted by higher-priority request %s (priority %d)", req.ID, req.Priority),
			[]string{req.ID})
	}
	return nil
}
