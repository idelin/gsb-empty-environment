package ownership

import (
	"fmt"
	"sort"
)

// Reconstruct plans and executes recovery of one lost object on target.
func (e *Engine) Reconstruct(obj ObjectID, target NodeID) (*ExecutionResult, error) {
	plan, err := e.PlanReconstruction(obj)
	if err != nil {
		return nil, err
	}
	return e.ExecutePlan(plan, target)
}

// PlanReconstruction walks the lineage DAG upward from root and returns the
// minimal topological task set needed to rebuild every missing object. Inputs
// that still have a live replica are skipped.
func (e *Engine) PlanReconstruction(root ObjectID) (*ReconstructionPlan, error) {
	e.mu.Lock()
	defer e.mu.Unlock()
	return e.planReconstructionLocked(root)
}

func (e *Engine) planReconstructionLocked(root ObjectID) (*ReconstructionPlan, error) {
	ob := e.objects[root]
	if ob == nil || !ob.alive {
		return nil, &ObjectLostError{Object: root, Cause: LossNoLineage, Detail: "object does not exist"}
	}
	if ob.ownerDied {
		return nil, &ObjectLostError{
			Object: root,
			Cause:  LossOwnerDied,
			Err:    &OwnerDiedError{Object: root, Owner: ob.owner, Detail: "cannot reconstruct after owner death"},
		}
	}
	if e.hasLiveReplicaLocked(ob) {
		return nil, fmt.Errorf("%w: %s", ErrReconstructionNotNeeded, root)
	}

	plan := &ReconstructionPlan{Root: root}
	skipped := make(map[ObjectID]bool)
	taskState := make(map[TaskID]int) // 1 visiting, 2 planned
	objectState := make(map[ObjectID]int)

	var visit func(ObjectID, bool) error
	visit = func(oid ObjectID, isRoot bool) error {
		target := e.objects[oid]
		if target == nil || !target.alive {
			return &ObjectLostError{Object: oid, Cause: LossMissingInput, Detail: "input object is gone"}
		}
		if target.ownerDied {
			return &ObjectLostError{
				Object: oid,
				Cause:  LossOwnerDied,
				Err:    &OwnerDiedError{Object: oid, Owner: target.owner, Detail: "input owner died"},
			}
		}
		if !isRoot && e.hasLiveReplicaLocked(target) {
			skipped[oid] = true
			return nil
		}
		switch objectState[oid] {
		case 1:
			return &ObjectLostError{Object: oid, Cause: LossCycle, Detail: "lineage contains a cycle"}
		case 2:
			return nil
		}
		objectState[oid] = 1

		entry := e.lineageByOutput[oid]
		if entry == nil || !entry.active {
			cause := LossNoLineage
			detail := "lineage was not retained"
			var causeErr error
			if target.lineageTrimmed {
				cause = LossLineageTrimmed
				detail = "lineage was evicted by the global budget"
				causeErr = target.lineageErr
			}
			return &ObjectLostError{Object: oid, Cause: cause, Detail: detail, Err: causeErr}
		}
		t := entry.task
		if t == nil {
			return &ObjectLostError{Object: oid, Cause: LossNoLineage, Detail: "task spec is gone"}
		}
		if !entry.spec.Deterministic {
			return &ObjectLostError{
				Object: oid,
				Cause:  LossNonDeterministic,
				Task:   t.id,
				Detail: "task is marked non-deterministic and cannot be replayed",
			}
		}
		if t.spec.MaxRetries >= 0 && t.retries >= t.spec.MaxRetries {
			return &ObjectLostError{
				Object: oid,
				Cause:  LossRetryExhausted,
				Task:   t.id,
				Err:    &RetryLimitError{Task: t.id, Object: oid, Used: t.retries, MaxRetries: t.spec.MaxRetries},
			}
		}
		switch taskState[t.id] {
		case 1:
			return &ObjectLostError{Object: oid, Cause: LossCycle, Task: t.id, Detail: "task lineage contains a cycle"}
		case 2:
			objectState[oid] = 2
			return nil
		}
		taskState[t.id] = 1
		for _, in := range entry.inputs {
			if err := visit(in, false); err != nil {
				return err
			}
		}
		taskState[t.id] = 2
		objectState[oid] = 2
		plan.Tasks = append(plan.Tasks, PlannedTask{
			TaskID:  t.id,
			Spec:    cloneTaskSpec(t.spec),
			Retries: t.retries,
		})
		return nil
	}

	if err := visit(root, true); err != nil {
		return nil, err
	}
	for oid := range skipped {
		plan.Skipped = append(plan.Skipped, oid)
	}
	sort.Slice(plan.Skipped, func(i, j int) bool { return plan.Skipped[i] < plan.Skipped[j] })
	live := e.liveNodesLocked()
	if len(live) > 0 {
		plan.Target = live[0]
	}
	return plan, nil
}

func (e *Engine) liveNodesLocked() []NodeID {
	out := make([]NodeID, 0, len(e.nodes))
	for id, n := range e.nodes {
		if n.alive {
			out = append(out, id)
		}
	}
	sort.Slice(out, func(i, j int) bool { return out[i] < out[j] })
	return out
}

// ExecutePlan simulates scheduling every planned task in topological order on
// target. Each task execution consumes one retry from its MaxRetries budget and
// materializes all of its outputs.
func (e *Engine) ExecutePlan(plan *ReconstructionPlan, target NodeID) (*ExecutionResult, error) {
	e.mu.Lock()
	defer e.mu.Unlock()
	if plan == nil {
		return nil, fmt.Errorf("%w: nil plan", ErrInvalidArgument)
	}
	root := e.objects[plan.Root]
	if root == nil || !root.alive {
		return nil, &ObjectLostError{Object: plan.Root, Cause: LossNoLineage, Detail: "root does not exist"}
	}
	if root.ownerDied {
		return nil, &ObjectLostError{
			Object: plan.Root,
			Cause:  LossOwnerDied,
			Err:    &OwnerDiedError{Object: plan.Root, Owner: root.owner, Detail: "root owner died"},
		}
	}
	if e.hasLiveReplicaLocked(root) {
		return nil, fmt.Errorf("%w: %s", ErrReconstructionNotNeeded, plan.Root)
	}
	if target == "" {
		target = plan.Target
	}
	if target == "" {
		live := e.liveNodesLocked()
		if len(live) == 0 {
			return nil, fmt.Errorf("%w: no live node to schedule reconstruction", ErrNodeDead)
		}
		target = live[0]
	}
	n := e.nodes[target]
	if n == nil {
		return nil, fmt.Errorf("%w: %s", ErrNodeNotFound, target)
	}
	if !n.alive {
		return nil, fmt.Errorf("%w: %s", ErrNodeDead, target)
	}

	result := &ExecutionResult{Root: plan.Root}
	recovered := make(map[ObjectID]bool)
	g := &gcQueue{e: e}
	for _, pt := range plan.Tasks {
		t := e.tasks[pt.TaskID]
		if t == nil {
			return result, fmt.Errorf("%w: %s", ErrTaskNotFound, pt.TaskID)
		}
		entry := e.lineageEntries[t.id]
		if entry == nil || !entry.active {
			return result, &ObjectLostError{
				Object: plan.Root,
				Cause:  LossLineageTrimmed,
				Task:   t.id,
				Detail: "lineage disappeared before scheduling",
			}
		}
		if !t.spec.Deterministic {
			return result, &ObjectLostError{
				Object: plan.Root,
				Cause:  LossNonDeterministic,
				Task:   t.id,
				Detail: "task became non-deterministic before scheduling",
			}
		}
		if t.spec.MaxRetries >= 0 && t.retries >= t.spec.MaxRetries {
			return result, &ObjectLostError{
				Object: plan.Root,
				Cause:  LossRetryExhausted,
				Task:   t.id,
				Err:    &RetryLimitError{Task: t.id, Object: plan.Root, Used: t.retries, MaxRetries: t.spec.MaxRetries},
			}
		}
		for _, in := range entry.inputs {
			ib := e.objects[in]
			if ib == nil || !ib.alive {
				return result, &ObjectLostError{Object: in, Cause: LossMissingInput, Task: t.id, Detail: "input vanished before execution"}
			}
			if ib.ownerDied {
				return result, &ObjectLostError{
					Object: in,
					Cause:  LossOwnerDied,
					Task:   t.id,
					Err:    &OwnerDiedError{Object: in, Owner: ib.owner, Detail: "input owner died before execution"},
				}
			}
			if !e.hasLiveReplicaLocked(ib) && !recovered[in] {
				return result, &ObjectLostError{Object: in, Cause: LossNoReplicas, Task: t.id, Detail: "input was not rebuilt earlier in the plan"}
			}
		}

		t.retries++
		t.attempts++
		for _, out := range t.spec.Outputs {
			ob := e.objects[out]
			if ob == nil || !ob.alive {
				return result, &ObjectLostError{Object: out, Cause: LossMissingInput, Task: t.id, Detail: "output object is gone"}
			}
			if ob.ownerDied {
				return result, &ObjectLostError{
					Object: out,
					Cause:  LossOwnerDied,
					Task:   t.id,
					Err:    &OwnerDiedError{Object: out, Owner: ob.owner, Detail: "output owner died"},
				}
			}
			if err := e.putReplicaLocked(ob, n); err != nil {
				return result, err
			}
			recovered[out] = true
		}
		result.Scheduled = append(result.Scheduled, ScheduledTask{
			Order:   len(result.Scheduled) + 1,
			TaskID:  t.id,
			Node:    target,
			Retries: t.retries,
			Outputs: append([]ObjectID(nil), t.spec.Outputs...),
		})
	}
	for oid := range recovered {
		result.Recovered = append(result.Recovered, oid)
	}
	sort.Slice(result.Recovered, func(i, j int) bool { return result.Recovered[i] < result.Recovered[j] })
	if !e.hasLiveReplicaLocked(root) {
		return result, &ObjectLostError{Object: plan.Root, Cause: LossNoReplicas, Detail: "plan did not materialize the root"}
	}
	g.run()
	return result, nil
}
