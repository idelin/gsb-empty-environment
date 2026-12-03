package affinitysched

// inputBytes sums the external shard footprint of a task.
func inputBytes(t *taskState) int64 {
	var total int64
	for _, in := range t.spec.Inputs {
		total += in.Size
	}
	return total
}

// readyScore is the global ready-priority. It blends the task's original
// upstream fan-in (unfinished-dependency weight, evaluated when it became
// ready) with its weighted input-byte footprint. Heavier fan-in and heavier
// inputs produce a higher score.
func readyScore(t *taskState) int64 {
	return int64(len(t.spec.DependsOn)) + 1 + inputBytes(t)
}

// pressureScore ranks consumers on a node that is under backpressure.
// ReleaseDFS favors the deepest consumer closest to a sink, with a large
// score boost so retained intermediates are drained depth-first; ReleaseFIFO
// preserves readiness order.
func (s *Scheduler) pressureScore(t *taskState) int64 {
	base := readyScore(t)
	if s.config.Release == ReleaseFIFO {
		return base
	}
	return base + int64(t.depth)*1_000_000 - int64(t.height)*1_000
}

// transferCost returns the expected bytes that must be fetched over the
// network (or from spilled storage) to run t on node n. External shards are
// free when any of their affinity hints names n; upstream outputs are free
// only while retained on n, otherwise their full size is charged.
func (s *Scheduler) transferCost(t *taskState, n *nodeState) int64 {
	var cost int64
	for _, in := range t.spec.Inputs {
		local := false
		for _, nodeID := range in.Affinity {
			if nodeID == n.spec.ID {
				local = true
				break
			}
		}
		if !local {
			cost += in.Size
		}
	}
	for _, depID := range t.spec.DependsOn {
		dep := s.tasks[depID]
		if dep.spilled || dep.retainNode != n.spec.ID {
			cost += dep.spec.OutputBytes
		}
	}
	return cost
}

// ExpectedTransferCost is the exported, node-targeted view of transferCost,
// useful for dashboards and tests.
func (s *Scheduler) ExpectedTransferCost(taskID, nodeID string) (int64, bool) {
	t, ok := s.tasks[taskID]
	if !ok {
		return 0, false
	}
	n, ok := s.nodes[nodeID]
	if !ok {
		return 0, false
	}
	return s.transferCost(t, n), true
}

// ReadyScore exposes the ready-priority of a task by ID.
func (s *Scheduler) ReadyScore(taskID string) (int64, bool) {
	t, ok := s.tasks[taskID]
	if !ok {
		return 0, false
	}
	return readyScore(t), true
}
