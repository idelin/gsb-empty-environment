package scheduler

import "fmt"

// PlanPod finds the best node for pod without mutating the cluster.
func (c *Cluster) PlanPod(pod Pod) (*Placement, error) {
	if pod.NodeName != "" {
		return nil, &UnschedulableError{
			Pod:     pod.Key(),
			Reasons: []string{"pod is already assigned"},
		}
	}
	if invalid := invalidResources(pod.Resources); invalid != "" {
		return nil, &UnschedulableError{
			Pod:     pod.Key(),
			Reasons: []string{fmt.Sprintf("invalid resource quantity %q", invalid)},
		}
	}
	candidates, reasons := c.feasibleCandidates(pod)
	if len(candidates) == 0 {
		if len(reasons) == 0 {
			reasons = []string{"no nodes in snapshot"}
		}
		return nil, &UnschedulableError{Pod: pod.Key(), Reasons: reasons}
	}
	chosen := candidates[0]
	placementPod := pod.Clone()
	placementPod.NodeName = chosen.node.Name
	return &Placement{
		Pod:      placementPod,
		NodeName: chosen.node.Name,
		Score:    chosen.score,
	}, nil
}

// SchedulePod atomically places pod into the snapshot. On failure the cluster
// is unchanged.
func (c *Cluster) SchedulePod(pod Pod) (*Placement, error) {
	if c.podExistsAssigned(pod) {
		return nil, &UnschedulableError{
			Pod:     pod.Key(),
			Reasons: []string{"pod is already assigned"},
		}
	}
	placement, err := c.PlanPod(pod)
	if err != nil {
		return nil, err
	}
	next := c.Clone()
	if c.podExists(pod) {
		keys := map[string]struct{}{pod.Key(): {}}
		next = next.removePods(keys)
	}
	next.addPod(placement.Pod, placement.NodeName)
	*c = *next
	return placement, nil
}

// PlanGang finds an atomic placement for every pending member of group without
// mutating the cluster. Additional pods are appended to group.Pods.
func (c *Cluster) PlanGang(group PodGroup, additional ...Pod) (*GangPlacement, error) {
	placement, _, err := c.planGang(group, additional)
	return placement, err
}

// ScheduleGang commits a gang only when every pending member can be placed.
// If any member fails, the original cluster remains byte-for-byte unchanged
// from the caller's perspective.
func (c *Cluster) ScheduleGang(group PodGroup, additional ...Pod) (*GangPlacement, error) {
	placement, next, err := c.planGang(group, additional)
	if err != nil {
		return nil, err
	}
	*c = *next
	return placement, nil
}

// SchedulePod is a convenience wrapper around Scheduler.Cluster.
func (s *Scheduler) SchedulePod(pod Pod) (*Placement, error) {
	return s.Cluster.SchedulePod(pod)
}

// ScheduleGang is a convenience wrapper around Scheduler.Cluster.
func (s *Scheduler) ScheduleGang(group PodGroup, additional ...Pod) (*GangPlacement, error) {
	return s.Cluster.ScheduleGang(group, additional...)
}

func invalidResources(resources ResourceList) string {
	for _, name := range sortedKeys(resources) {
		if resources[name] < 0 {
			return name
		}
	}
	return ""
}
