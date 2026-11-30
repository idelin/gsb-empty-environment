package scheduler

import "fmt"

const maxGangSearchStates = 250000

type gangSearch struct {
	state       *Cluster
	pending     []Pod
	choices     []string
	scores      []int64
	assigned    []bool
	remaining   int
	visited     int
	limitHit    bool
	lastReasons []string
}

func (c *Cluster) planGang(group PodGroup, additional []Pod) (*GangPlacement, *Cluster, error) {
	allPods := make([]Pod, 0, len(group.Pods)+len(additional))
	for _, pod := range group.Pods {
		allPods = append(allPods, pod.Clone())
	}
	for _, pod := range additional {
		allPods = append(allPods, pod.Clone())
	}
	groupName := group.Name
	if groupName == "" {
		for _, pod := range allPods {
			if pod.GroupName != "" {
				groupName = pod.GroupName
				break
			}
		}
	}
	if group.MinMember <= 0 {
		return nil, c, &GangUnschedulableError{
			Group:   groupName,
			Reasons: []string{"minMember must be positive"},
		}
	}
	if len(allPods) == 0 {
		return nil, c, &GangUnschedulableError{
			Group:   groupName,
			Reasons: []string{"group has no pods"},
		}
	}

	working := c.Clone()
	memberKeys := map[string]struct{}{}
	if groupName != "" {
		for _, pod := range working.Pods {
			if pod.GroupName == groupName && pod.NodeName != "" && !pod.Terminating {
				memberKeys[pod.Key()] = struct{}{}
			}
		}
	}

	pending := make([]Pod, 0, len(allPods))
	seen := map[string]struct{}{}
	for _, pod := range allPods {
		if _, duplicate := seen[pod.Key()]; duplicate {
			return nil, c, &GangUnschedulableError{
				Group:   groupName,
				Reasons: []string{fmt.Sprintf("duplicate group member %s", pod.Key())},
			}
		}
		seen[pod.Key()] = struct{}{}
		if pod.GroupName == "" {
			pod.GroupName = groupName
		}
		if invalid := invalidResources(pod.Resources); invalid != "" {
			return nil, c, &GangUnschedulableError{
				Group:   groupName,
				Reasons: []string{fmt.Sprintf("invalid resource quantity %q on %s", invalid, pod.Key())},
			}
		}
		if pod.NodeName != "" {
			memberKeys[pod.Key()] = struct{}{}
			if !c.podExists(pod) {
				exists := false
				for _, node := range working.Nodes {
					if node.Name == pod.NodeName {
						exists = true
						break
					}
				}
				if !exists {
					return nil, c, &GangUnschedulableError{
						Group:   groupName,
						Reasons: []string{fmt.Sprintf("assigned member %s references unknown node %s", pod.Key(), pod.NodeName)},
					}
				}
				working.Pods = append(working.Pods, pod)
			}
			continue
		}
		if c.podExistsAssigned(pod) {
			return nil, c, &GangUnschedulableError{
				Group:   groupName,
				Reasons: []string{fmt.Sprintf("member %s is already assigned", pod.Key())},
			}
		}
		pending = append(pending, pod)
	}

	if len(memberKeys)+len(pending) < group.MinMember {
		return nil, c, &GangUnschedulableError{
			Group: groupName,
			Reasons: []string{fmt.Sprintf(
				"only %d members are available, minMember is %d",
				len(memberKeys)+len(pending), group.MinMember,
			)},
		}
	}
	if len(pending) == 0 {
		return &GangPlacement{Group: groupName}, working, nil
	}

	// A pending pod may already be present in the snapshot. Remove the stale
	// pending copy before assigning it, otherwise capacity would be counted
	// twice.
	pendingKeys := make(map[string]struct{}, len(pending))
	for _, pod := range pending {
		pendingKeys[pod.Key()] = struct{}{}
	}
	filteredPods := working.Pods[:0]
	for _, pod := range working.Pods {
		if _, isPending := pendingKeys[pod.Key()]; isPending && pod.NodeName == "" {
			continue
		}
		filteredPods = append(filteredPods, pod)
	}
	working.Pods = filteredPods

	search := &gangSearch{
		state:     working,
		pending:   pending,
		choices:   make([]string, len(pending)),
		scores:    make([]int64, len(pending)),
		assigned:  make([]bool, len(pending)),
		remaining: len(pending),
	}
	if !search.run() {
		if search.limitHit {
			return nil, c, fmt.Errorf("%w: group %s", ErrSearchLimit, groupName)
		}
		reasons := search.lastReasons
		if len(reasons) == 0 {
			reasons = []string{"no node satisfies all hard constraints for every member"}
		}
		return nil, c, &GangUnschedulableError{Group: groupName, Reasons: reasons}
	}

	placements := make([]Placement, len(pending))
	var totalScore int64
	for i, pod := range pending {
		placedPod := pod.Clone()
		placedPod.NodeName = search.choices[i]
		placements[i] = Placement{
			Pod:      placedPod,
			NodeName: search.choices[i],
			Score:    search.scores[i],
		}
		totalScore += search.scores[i]
	}
	return &GangPlacement{
		Group:      groupName,
		Placements: placements,
		Score:      totalScore,
	}, search.state, nil
}

func (s *gangSearch) run() bool {
	if s.remaining == 0 {
		return true
	}
	s.visited++
	if s.visited > maxGangSearchStates {
		s.limitHit = true
		return false
	}

	bestIndex := -1
	var bestCandidates []candidate
	var bestReasons []string
	for i, pod := range s.pending {
		if s.assigned[i] {
			continue
		}
		candidates, reasons := s.state.feasibleCandidates(pod)
		if len(candidates) == 0 {
			s.lastReasons = reasons
			return false
		}
		if bestIndex == -1 || len(candidates) < len(bestCandidates) {
			bestIndex = i
			bestCandidates = candidates
			bestReasons = reasons
		}
	}
	if bestIndex == -1 {
		return true
	}

	for _, candidate := range bestCandidates {
		pod := s.pending[bestIndex]
		s.state.addPod(pod, candidate.node.Name)
		s.assigned[bestIndex] = true
		s.remaining--
		s.choices[bestIndex] = candidate.node.Name
		s.scores[bestIndex] = candidate.score

		if s.run() {
			return true
		}

		s.remaining++
		s.assigned[bestIndex] = false
		s.choices[bestIndex] = ""
		s.scores[bestIndex] = 0
		s.state.Pods = s.state.Pods[:len(s.state.Pods)-1]
		if s.limitHit {
			break
		}
	}
	if !s.limitHit && len(bestReasons) > 0 {
		s.lastReasons = bestReasons
	}
	return false
}
