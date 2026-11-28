package gang

import (
	"math"
	"sort"
	"strings"
)

const (
	maxPreemptionSearchStates = 1000000
	preemptionEpsilon         = 1e-9
)

type victimCandidate struct {
	victims    []*jobRecord
	allocation *Allocation
	cost       float64
	disruption int
	victimGPUs int
	key        string
}

func (s *Scheduler) selectPreemptionLocked(
	target *jobRecord,
	budget float64,
	occupancy map[string]string,
	reservations map[string]string,
) (*victimCandidate, float64) {
	var lower []*jobRecord
	for _, record := range s.jobs {
		if record.status != JobRunning || record.allocation == nil {
			continue
		}
		if record.job.Priority >= target.job.Priority {
			continue
		}
		lower = append(lower, record)
	}
	sort.Slice(lower, func(i, j int) bool {
		if lower[i].job.Priority != lower[j].job.Priority {
			return lower[i].job.Priority < lower[j].job.Priority
		}
		return lower[i].job.ID < lower[j].job.ID
	})

	maxVictims := s.config.MaxPreemptionVictims
	if maxVictims <= 0 {
		maxVictims = defaultMaxPreemptionVictims
	}
	if maxVictims > len(lower) {
		maxVictims = len(lower)
	}

	best, minFeasible := enumerateVictimSets(
		s, target, lower, maxVictims, budget, occupancy, reservations, true,
	)
	if best == nil && !math.IsInf(budget, 1) && len(lower) > 0 {
		_, unlimitedMin := enumerateVictimSets(
			s, target, lower, maxVictims, math.Inf(1), occupancy, reservations, false,
		)
		if !math.IsInf(unlimitedMin, 1) {
			minFeasible = unlimitedMin
		}
	}
	return best, minFeasible
}

func enumerateVictimSets(
	s *Scheduler,
	target *jobRecord,
	lower []*jobRecord,
	maxVictims int,
	budget float64,
	occupancy map[string]string,
	reservations map[string]string,
	selectBest bool,
) (*victimCandidate, float64) {
	minFeasible := math.Inf(1)
	var best *victimCandidate
	var chosen []*jobRecord
	states := 0

	var walk func(idx int, cost float64)
	walk = func(idx int, cost float64) {
		if states >= maxPreemptionSearchStates {
			return
		}
		states++
		if cost > budget+preemptionEpsilon {
			return
		}
		if idx >= len(lower) {
			if len(chosen) == 0 {
				return
			}
			candidate := s.evaluateVictimSet(
				target, append([]*jobRecord(nil), chosen...), occupancy, reservations,
			)
			if candidate == nil {
				return
			}
			if candidate.cost < minFeasible {
				minFeasible = candidate.cost
			}
			if !selectBest || candidate.cost > budget+preemptionEpsilon {
				return
			}
			if best == nil || victimCandidateBetter(candidate, best) {
				best = candidate
			}
			return
		}

		if len(chosen) < maxVictims {
			record := lower[idx]
			chosen = append(chosen, record)
			walk(idx+1, cost+victimCost(record))
			chosen = chosen[:len(chosen)-1]
		}
		walk(idx+1, cost)
	}
	walk(0, 0)
	return best, minFeasible
}

func victimCost(record *jobRecord) float64 {
	if record == nil || record.allocation == nil {
		return 0
	}
	return record.job.SunkGPUHours(len(record.allocation.GPUIDs))
}

func (s *Scheduler) evaluateVictimSet(
	target *jobRecord,
	victims []*jobRecord,
	occupancy map[string]string,
	reservations map[string]string,
) *victimCandidate {
	victimSet := make(map[string]struct{}, len(victims))
	cost := 0.0
	victimGPUs := 0
	nextOccupancy := make(map[string]string, len(occupancy))
	for gpuID, owner := range occupancy {
		nextOccupancy[gpuID] = owner
	}
	for _, victim := range victims {
		if victim == nil || victim.status != JobRunning || victim.allocation == nil {
			return nil
		}
		if victim.job.Priority >= target.job.Priority {
			return nil
		}
		victimSet[victim.job.ID] = struct{}{}
		cost += victimCost(victim)
		victimGPUs += len(victim.allocation.GPUIDs)
		for _, gpuID := range victim.allocation.GPUIDs {
			delete(nextOccupancy, gpuID)
		}
	}

	allocation, err := PlanGangWithReservations(s.topology, target.job, nextOccupancy, reservations)
	if err != nil || allocation == nil {
		return nil
	}
	disruption := topologyDisruption(s, allocation, victimSet)
	return &victimCandidate{
		victims:    append([]*jobRecord(nil), victims...),
		allocation: allocation,
		cost:       cost,
		disruption: disruption,
		victimGPUs: victimGPUs,
		key:        victimSetKey(victims),
	}
}

func topologyDisruption(s *Scheduler, allocation *Allocation, victims map[string]struct{}) int {
	targetNodes := make(map[string]struct{}, len(allocation.NodeIDs))
	for _, nodeID := range allocation.NodeIDs {
		targetNodes[nodeID] = struct{}{}
	}
	damage := 0
	for _, record := range s.jobs {
		if record.status != JobRunning || record.allocation == nil {
			continue
		}
		if _, evicted := victims[record.job.ID]; evicted {
			continue
		}
		sharedTarget := false
		sharedVictim := false
		for _, gpuID := range record.allocation.GPUIDs {
			gpu := s.topology.gpuByID[gpuID]
			if gpu == nil {
				continue
			}
			if _, ok := targetNodes[gpu.NodeID]; ok {
				sharedTarget = true
			}
			if victimOnNode(s, victims, gpu.NodeID) {
				sharedVictim = true
			}
		}
		if sharedTarget {
			damage++
		}
		if sharedVictim {
			damage++
		}
	}
	return damage
}

func victimOnNode(s *Scheduler, victims map[string]struct{}, nodeID string) bool {
	for jobID := range victims {
		record := s.jobs[jobID]
		if record == nil || record.allocation == nil {
			continue
		}
		for _, gpuID := range record.allocation.GPUIDs {
			gpu := s.topology.gpuByID[gpuID]
			if gpu != nil && gpu.NodeID == nodeID {
				return true
			}
		}
	}
	return false
}

func victimCandidateBetter(a, b *victimCandidate) bool {
	if a == nil {
		return false
	}
	if b == nil {
		return true
	}
	if math.Abs(a.cost-b.cost) > preemptionEpsilon {
		return a.cost < b.cost
	}
	if len(a.victims) != len(b.victims) {
		return len(a.victims) < len(b.victims)
	}
	if a.disruption != b.disruption {
		return a.disruption < b.disruption
	}
	if a.victimGPUs != b.victimGPUs {
		return a.victimGPUs < b.victimGPUs
	}
	return a.key < b.key
}

func victimSetKey(victims []*jobRecord) string {
	ids := make([]string, 0, len(victims))
	for _, victim := range victims {
		ids = append(ids, victim.job.ID)
	}
	sort.Strings(ids)
	return strings.Join(ids, "\x00")
}
