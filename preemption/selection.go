package preemption

func NewCandidate(node *Node, victims []*Pod, numPDBViolations int) *Candidate {
	candidate := &Candidate{
		NodeName:         node.Name,
		Node:             node,
		Victims:          append([]*Pod(nil), victims...),
		VictimUIDs:       make([]string, 0, len(victims)),
		NumPDBViolations: numPDBViolations,
		VictimCount:      len(victims),
	}
	for index, victim := range victims {
		if victim == nil {
			continue
		}
		candidate.VictimUIDs = append(candidate.VictimUIDs, victim.UID)
		candidate.PrioritySum += int64(victim.Priority)
		if index == 0 || victim.Priority > candidate.HighestPriority {
			candidate.HighestPriority = victim.Priority
		}
		if victim.CreatedAt.After(candidate.LatestStartedAt) {
			candidate.LatestStartedAt = victim.CreatedAt
		}
		if victim.Priority == candidate.HighestPriority && victim.CreatedAt.After(candidate.HighestPriorityStartedAt) {
			candidate.HighestPriorityStartedAt = victim.CreatedAt
		}
	}
	return candidate
}

func CompareCandidates(left, right *Candidate) int {
	if left == nil || right == nil {
		switch {
		case left == nil && right == nil:
			return 0
		case left == nil:
			return 1
		default:
			return -1
		}
	}
	if left.NumPDBViolations != right.NumPDBViolations {
		return left.NumPDBViolations - right.NumPDBViolations
	}
	if left.HighestPriority != right.HighestPriority {
		if left.HighestPriority < right.HighestPriority {
			return -1
		}
		return 1
	}
	if left.PrioritySum != right.PrioritySum {
		if left.PrioritySum < right.PrioritySum {
			return -1
		}
		return 1
	}
	if left.VictimCount != right.VictimCount {
		return left.VictimCount - right.VictimCount
	}
	if !left.LatestStartedAt.Equal(right.LatestStartedAt) {
		if left.LatestStartedAt.After(right.LatestStartedAt) {
			return -1
		}
		return 1
	}
	return 0
}

func PickOneNodeForPreemption(candidates []*Candidate) *Candidate {
	if len(candidates) == 0 {
		return nil
	}
	winner := candidates[0]
	for _, candidate := range candidates[1:] {
		if CompareCandidates(candidate, winner) < 0 {
			winner = candidate
		}
	}
	return winner
}
