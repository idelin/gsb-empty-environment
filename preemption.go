package scheduler

import (
	"fmt"
	"sort"
	"strings"
)

const maxPreemptionSubsets = 1000000

// PlanPreemption finds the best safe victim set that makes pod schedulable.
// The method is pure: neither victims nor placements are committed.
func (c *Cluster) PlanPreemption(pod Pod) (*PreemptionPlan, error) {
	if _, err := c.PlanPod(pod); err == nil {
		return nil, ErrPreemptionNotNeeded
	}
	if pod.NodeName != "" {
		return nil, &PreemptionError{Preemptor: pod.Key(), Reasons: []string{"pod is already assigned"}}
	}
	candidates := c.preemptionCandidates(pod.Priority, pod.GroupName, map[string]struct{}{pod.Key(): {}})
	return c.searchPreemption(pod, nil, nil, candidates)
}

// PlanGangPreemption finds a safe victim set and an atomic placement for every
// pending gang member. Additional pods are appended to group.Pods.
func (c *Cluster) PlanGangPreemption(group PodGroup, additional ...Pod) (*PreemptionPlan, error) {
	if _, err := c.PlanGang(group, additional...); err == nil {
		return nil, ErrPreemptionNotNeeded
	}
	allPods := make([]Pod, 0, len(group.Pods)+len(additional))
	allPods = append(allPods, group.Pods...)
	allPods = append(allPods, additional...)
	groupName := group.Name
	if groupName == "" {
		for _, pod := range allPods {
			if pod.GroupName != "" {
				groupName = pod.GroupName
				break
			}
		}
	}
	minPriority := int32(0)
	foundPending := false
	excluded := map[string]struct{}{}
	for _, pod := range allPods {
		excluded[pod.Key()] = struct{}{}
		if pod.NodeName != "" {
			continue
		}
		if !foundPending || pod.Priority < minPriority {
			minPriority = pod.Priority
			foundPending = true
		}
	}
	if !foundPending {
		return nil, &PreemptionError{
			Preemptor: groupName,
			Reasons:   []string{"gang has no pending members"},
		}
	}
	candidates := c.preemptionCandidates(minPriority, groupName, excluded)
	groupCopy := group
	groupCopy.Name = groupName
	groupCopy.Pods = clonePods(allPods)
	return c.searchPreemption(Pod{Name: groupName, GroupName: groupName}, &groupCopy, nil, candidates)
}

// PlanPreemptionForGang is an alias for PlanGangPreemption.
func (c *Cluster) PlanPreemptionForGang(group PodGroup, additional ...Pod) (*PreemptionPlan, error) {
	return c.PlanGangPreemption(group, additional...)
}

// PlanPreemption is a convenience wrapper around Scheduler.Cluster.
func (s *Scheduler) PlanPreemption(pod Pod) (*PreemptionPlan, error) {
	return s.Cluster.PlanPreemption(pod)
}

// PlanGangPreemption is a convenience wrapper around Scheduler.Cluster.
func (s *Scheduler) PlanGangPreemption(group PodGroup, additional ...Pod) (*PreemptionPlan, error) {
	return s.Cluster.PlanGangPreemption(group, additional...)
}

// ApplyPreemptionPlan removes the planned victims and commits all planned
// placements. Validation is performed on a copy first, so a stale or invalid
// plan leaves the cluster untouched.
func (c *Cluster) ApplyPreemptionPlan(plan *PreemptionPlan) error {
	if plan == nil {
		return fmt.Errorf("nil preemption plan")
	}
	working := c.Clone()
	victimKeys := make(map[string]struct{}, len(plan.Victims))
	minPreemptorPriority := plan.Preemptor.Priority
	if plan.Group != nil {
		foundPending := false
		for _, pod := range plan.Group.Pods {
			if pod.NodeName != "" {
				continue
			}
			if !foundPending || pod.Priority < minPreemptorPriority {
				minPreemptorPriority = pod.Priority
				foundPending = true
			}
		}
		if !foundPending {
			minPreemptorPriority = plan.Preemptor.Priority
		}
	}
	for _, victim := range plan.Victims {
		if !c.podExists(victim) {
			return fmt.Errorf("victim %s no longer exists", victim.Key())
		}
		if victim.Priority >= minPreemptorPriority {
			return fmt.Errorf("victim %s does not have strictly lower priority", victim.Key())
		}
		victimKeys[victim.Key()] = struct{}{}
	}
	if _, _, ok := c.evaluatePDBs(plan.Victims); !ok {
		return fmt.Errorf("preemption plan would violate a pod disruption budget")
	}
	working = working.removePods(victimKeys)
	nodeNames := map[string]struct{}{}
	for _, node := range working.Nodes {
		nodeNames[node.Name] = struct{}{}
	}
	for _, placement := range plan.Placements {
		if _, exists := nodeNames[placement.NodeName]; !exists {
			return fmt.Errorf("placement references unknown node %s", placement.NodeName)
		}
		if working.podExists(placement.Pod) {
			return fmt.Errorf("preemptor %s already exists", placement.Pod.Key())
		}
		working.addPod(placement.Pod, placement.NodeName)
	}
	*c = *working
	return nil
}

// ApplyPreemptionPlan is a convenience wrapper around Scheduler.Cluster.
func (s *Scheduler) ApplyPreemptionPlan(plan *PreemptionPlan) error {
	return s.Cluster.ApplyPreemptionPlan(plan)
}

// PreemptionError reports why a safe plan could not be produced.
type PreemptionError struct {
	Preemptor string
	Reasons   []string
}

func (e *PreemptionError) Error() string {
	if len(e.Reasons) == 0 {
		return fmt.Sprintf("%s: %s", ErrPreemptionImpossible, e.Preemptor)
	}
	return fmt.Sprintf("%s: %s: %s", ErrPreemptionImpossible, e.Preemptor, strings.Join(e.Reasons, "; "))
}

// Unwrap makes errors.Is(err, ErrPreemptionImpossible) work.
func (e *PreemptionError) Unwrap() error { return ErrPreemptionImpossible }

func (c *Cluster) preemptionCandidates(maxPriority int32, groupName string, excluded map[string]struct{}) []Pod {
	candidates := make([]Pod, 0)
	for _, pod := range c.Pods {
		if pod.NodeName == "" || pod.Terminating {
			continue
		}
		if pod.Priority >= maxPriority {
			continue
		}
		if groupName != "" && pod.GroupName == groupName {
			continue
		}
		if _, skip := excluded[pod.Key()]; skip {
			continue
		}
		candidates = append(candidates, pod.Clone())
	}
	sort.Slice(candidates, func(i, j int) bool {
		return candidates[i].Key() < candidates[j].Key()
	})
	return candidates
}

func (c *Cluster) searchPreemption(
	preemptor Pod,
	group *PodGroup,
	additional []Pod,
	candidates []Pod,
) (*PreemptionPlan, error) {
	if len(candidates) == 0 {
		return nil, &PreemptionError{
			Preemptor: preemptor.Key(),
			Reasons:   []string{"no strictly lower-priority pods exist"},
		}
	}

	var best *PreemptionPlan
	subsetVisited := 0
	limitHit := false
	chosen := make([]Pod, 0, len(candidates))

	var visit func(start int)
	visit = func(start int) {
		if limitHit {
			return
		}
		for i := start; i < len(candidates); i++ {
			chosen = append(chosen, candidates[i])
			subsetVisited++
			if subsetVisited > maxPreemptionSubsets {
				limitHit = true
				chosen = chosen[:len(chosen)-1]
				return
			}

			affected, protected, pdbOK := c.evaluatePDBs(chosen)
			if pdbOK {
				keys := make(map[string]struct{}, len(chosen))
				for _, victim := range chosen {
					keys[victim.Key()] = struct{}{}
				}
				simulated := c.removePods(keys)
				var placements []Placement
				var err error
				if group == nil {
					var placement *Placement
					placement, err = simulated.PlanPod(preemptor)
					if err == nil {
						placements = []Placement{*placement}
					}
				} else {
					var gangPlacement *GangPlacement
					gangPlacement, err = simulated.PlanGang(*group, additional...)
					if err == nil {
						placements = gangPlacement.Placements
					}
				}
				if err == nil {
					cost := costForVictims(chosen, affected, protected)
					if best == nil || preemptionCostLess(cost, victimKeys(chosen), best.Cost, victimKeys(best.Victims)) {
						plan := &PreemptionPlan{
							Preemptor:  preemptor.Clone(),
							Victims:    clonePods(chosen),
							Placements: clonePlacements(placements),
							Cost:       cost,
						}
						if group != nil {
							groupCopy := *group
							groupCopy.Pods = clonePods(group.Pods)
							plan.Group = &groupCopy
						}
						best = plan
					}
				}
			}

			visit(i + 1)
			chosen = chosen[:len(chosen)-1]
			if limitHit {
				return
			}
		}
	}
	visit(0)

	if best == nil {
		if limitHit {
			return nil, fmt.Errorf("%w: preemption for %s", ErrSearchLimit, preemptor.Key())
		}
		return nil, &PreemptionError{
			Preemptor: preemptor.Key(),
			Reasons:   []string{"every lower-priority victim set either violates a PDB or leaves a hard constraint unsatisfied"},
		}
	}
	sort.Slice(best.Victims, func(i, j int) bool {
		return best.Victims[i].Key() < best.Victims[j].Key()
	})
	return best, nil
}

func (c *Cluster) evaluatePDBs(victims []Pod) (affected int, protected int, ok bool) {
	victimSet := make(map[string]struct{}, len(victims))
	for _, victim := range victims {
		victimSet[victim.Key()] = struct{}{}
	}
	protectedSet := map[string]struct{}{}
	for _, budget := range c.PDBs {
		healthy := 0
		evicted := 0
		for _, pod := range c.Pods {
			if pod.NodeName == "" || pod.Terminating {
				continue
			}
			if budget.Namespace != "" && pod.Namespace != budget.Namespace {
				continue
			}
			if !budget.Selector.Matches(pod.Labels) {
				continue
			}
			healthy++
			if _, isVictim := victimSet[pod.Key()]; isVictim {
				evicted++
				protectedSet[pod.Key()] = struct{}{}
			}
		}
		if evicted > 0 {
			affected++
			minAvailable := budget.MinAvailable
			if minAvailable < 0 {
				minAvailable = 0
			}
			if healthy-evicted < minAvailable {
				return affected, len(protectedSet), false
			}
		}
	}
	return affected, len(protectedSet), true
}

func costForVictims(victims []Pod, affected, protected int) PreemptionCost {
	cost := PreemptionCost{
		PDBsAffected:      affected,
		ProtectedVictims:  protected,
		VictimCount:       len(victims),
		MaxVictimPriority: 0,
	}
	if len(victims) == 0 {
		return cost
	}
	cost.MaxVictimPriority = victims[0].Priority
	for _, victim := range victims[1:] {
		if victim.Priority > cost.MaxVictimPriority {
			cost.MaxVictimPriority = victim.Priority
		}
	}
	return cost
}

// preemptionCostLess applies the required deterministic ordering:
// fewer affected PDBs, lower highest victim priority, fewer victims, then
// lexicographic victim names.
func preemptionCostLess(left PreemptionCost, leftNames []string, right PreemptionCost, rightNames []string) bool {
	if left.PDBsAffected != right.PDBsAffected {
		return left.PDBsAffected < right.PDBsAffected
	}
	if left.MaxVictimPriority != right.MaxVictimPriority {
		return left.MaxVictimPriority < right.MaxVictimPriority
	}
	if left.VictimCount != right.VictimCount {
		return left.VictimCount < right.VictimCount
	}
	for i := 0; i < len(leftNames) && i < len(rightNames); i++ {
		if leftNames[i] != rightNames[i] {
			return leftNames[i] < rightNames[i]
		}
	}
	return len(leftNames) < len(rightNames)
}

func victimKeys(pods []Pod) []string {
	keys := make([]string, len(pods))
	for i, pod := range pods {
		keys[i] = pod.Key()
	}
	sort.Strings(keys)
	return keys
}

func clonePods(pods []Pod) []Pod {
	out := make([]Pod, len(pods))
	for i, pod := range pods {
		out[i] = pod.Clone()
	}
	return out
}

func clonePlacements(placements []Placement) []Placement {
	out := make([]Placement, len(placements))
	for i, placement := range placements {
		out[i] = placement
		out[i].Pod = placement.Pod.Clone()
	}
	return out
}
