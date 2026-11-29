package ownership

import (
	"errors"
	"fmt"
	"sort"
)

// SubmitTask registers a task, creates its output objects, takes Submitted refs
// on every input occurrence, and registers retained lineage.
func (e *Engine) SubmitTask(spec TaskSpec) (TaskInfo, error) {
	e.mu.Lock()
	defer e.mu.Unlock()

	if spec.ID == "" {
		return TaskInfo{}, fmt.Errorf("%w: empty task id", ErrInvalidArgument)
	}
	if spec.Owner == "" {
		return TaskInfo{}, fmt.Errorf("%w: empty task owner", ErrInvalidArgument)
	}
	if _, ok := e.tasks[spec.ID]; ok {
		return TaskInfo{}, fmt.Errorf("%w: %s", ErrDuplicateTask, spec.ID)
	}
	owner := e.nodes[spec.Owner]
	if owner == nil {
		return TaskInfo{}, fmt.Errorf("%w: %s", ErrNodeNotFound, spec.Owner)
	}
	if !owner.alive {
		return TaskInfo{}, fmt.Errorf("%w: %s", ErrNodeDead, spec.Owner)
	}
	if len(spec.Outputs) == 0 {
		return TaskInfo{}, fmt.Errorf("%w: task %s has no outputs", ErrInvalidArgument, spec.ID)
	}
	outputSeen := make(map[ObjectID]struct{}, len(spec.Outputs))
	for _, out := range spec.Outputs {
		if out == "" {
			return TaskInfo{}, fmt.Errorf("%w: empty output id", ErrInvalidArgument)
		}
		if _, ok := outputSeen[out]; ok {
			return TaskInfo{}, fmt.Errorf("%w: duplicate output %s", ErrInvalidArgument, out)
		}
		outputSeen[out] = struct{}{}
		if _, ok := e.objects[out]; ok {
			return TaskInfo{}, fmt.Errorf("%w: %s", ErrDuplicateObject, out)
		}
		if spec.OutputSizes != nil && spec.OutputSizes[out] < 0 {
			return TaskInfo{}, fmt.Errorf("%w: negative output size", ErrInvalidArgument)
		}
	}
	for _, in := range spec.Inputs {
		ob := e.objects[in]
		if ob == nil {
			return TaskInfo{}, fmt.Errorf("%w: input %s", ErrObjectNotFound, in)
		}
		if !ob.alive {
			return TaskInfo{}, fmt.Errorf("%w: input %s", ErrObjectCollected, in)
		}
		if ob.ownerDied {
			return TaskInfo{}, &OwnerDiedError{Object: in, Owner: ob.owner, Task: spec.ID, Detail: "input owner died"}
		}
		if ob.pendingErr != nil {
			return TaskInfo{}, ob.pendingErr
		}
	}

	spec = cloneTaskSpec(spec)
	created := make([]ObjectID, 0, len(spec.Outputs))
	for _, out := range spec.Outputs {
		size := int64(0)
		if spec.OutputSizes != nil {
			size = spec.OutputSizes[out]
		}
		if err := e.createObjectLocked(spec.Owner, out, size); err != nil {
			for _, id := range created {
				delete(e.objects, id)
			}
			return TaskInfo{}, err
		}
		e.objects[out].pending = true
		created = append(created, out)
	}

	t := &taskState{
		id:        spec.ID,
		owner:     spec.Owner,
		spec:      spec,
		state:     TaskSubmitted,
		submitted: append([]ObjectID(nil), spec.Inputs...),
		seq:       e.nextSeqLocked(),
	}
	e.tasks[t.id] = t
	for _, in := range t.submitted {
		if ob := e.objects[in]; ob != nil && ob.alive {
			ob.refs.add(RefSubmitted, 1)
		}
	}
	e.registerLineageLocked(t)
	return taskInfo(t, e.lineageEntries[t.id] != nil), nil
}

// FinishTask materializes all outputs on node and releases the Submitted refs.
// An empty node means the task owner.
func (e *Engine) FinishTask(taskID TaskID, node NodeID) error {
	e.mu.Lock()
	defer e.mu.Unlock()

	t := e.tasks[taskID]
	if t == nil {
		return fmt.Errorf("%w: %s", ErrTaskNotFound, taskID)
	}
	if t.state != TaskSubmitted {
		return fmt.Errorf("%w: state %s", ErrTaskFinished, t.state)
	}
	if node == "" {
		node = t.spec.Owner
	}
	n := e.nodes[node]
	if n == nil {
		return fmt.Errorf("%w: %s", ErrNodeNotFound, node)
	}
	if !n.alive {
		return fmt.Errorf("%w: %s", ErrNodeDead, node)
	}
	for _, in := range distinctInputs(t.spec.Inputs) {
		if ob := e.objects[in]; ob != nil && ob.ownerDied {
			return &OwnerDiedError{Object: in, Owner: ob.owner, Task: taskID, Detail: "cannot finish task"}
		}
	}
	for _, out := range t.spec.Outputs {
		ob := e.objects[out]
		if ob == nil {
			return fmt.Errorf("%w: output %s", ErrObjectNotFound, out)
		}
		if !ob.alive {
			return fmt.Errorf("%w: output %s", ErrObjectCollected, out)
		}
		if ob.ownerDied {
			return &OwnerDiedError{Object: out, Owner: ob.owner, Task: taskID, Detail: "output owner died"}
		}
	}
	for _, out := range t.spec.Outputs {
		ob := e.objects[out]
		if err := e.putReplicaLocked(ob, n); err != nil {
			return err
		}
		ob.pending = false
	}
	t.state = TaskFinished
	t.attempts++
	submitted := t.submitted
	t.submitted = nil
	g := &gcQueue{e: e}
	for _, in := range submitted {
		if ob := e.objects[in]; ob != nil && ob.alive {
			e.decRefLocked(ob, RefSubmitted, g)
		}
	}
	g.run()
	return nil
}

// FailTask terminates a submitted task with cause and propagates the failure to
// downstream tasks that consume its outputs.
func (e *Engine) FailTask(taskID TaskID, cause error) error {
	e.mu.Lock()
	defer e.mu.Unlock()
	t := e.tasks[taskID]
	if t == nil {
		return fmt.Errorf("%w: %s", ErrTaskNotFound, taskID)
	}
	if t.state != TaskSubmitted {
		return fmt.Errorf("%w: state %s", ErrTaskFinished, t.state)
	}
	if cause == nil {
		cause = errors.New("ownership: task failed")
	}
	g := &gcQueue{e: e}
	affected := e.failTaskLocked(t, cause, g)
	e.propagateFailuresLocked(affected, g)
	g.run()
	return nil
}

func (e *Engine) failTaskLocked(t *taskState, cause error, g *gcQueue) []ObjectID {
	if t == nil || t.state != TaskSubmitted {
		return nil
	}
	t.state = TaskFailed
	t.err = cause
	submitted := t.submitted
	t.submitted = nil
	for _, in := range submitted {
		if ob := e.objects[in]; ob != nil && ob.alive {
			e.decRefLocked(ob, RefSubmitted, g)
		}
	}
	var affected []ObjectID
	for _, out := range t.spec.Outputs {
		ob := e.objects[out]
		if ob == nil || !ob.alive {
			continue
		}
		e.removeAllReplicasLocked(ob, false)
		ob.pending = false
		ob.lost = true
		ob.pendingErr = cause
		e.detachOutputEntryLocked(ob, g)
		affected = append(affected, out)
	}
	return affected
}

func (e *Engine) detachOutputEntryLocked(ob *objectState, g *gcQueue) {
	if ob == nil || ob.entry == nil {
		return
	}
	entry := ob.entry
	ob.entry = nil
	entry.holders--
	if entry.holders <= 0 {
		e.dropLineageLocked(entry, false, g)
	}
}

func (e *Engine) propagateFailuresLocked(initial []ObjectID, g *gcQueue) []TaskID {
	if len(initial) == 0 {
		return nil
	}
	tasks := e.sortedTasksLocked()
	queue := append([]ObjectID(nil), initial...)
	seenObject := make(map[ObjectID]bool, len(queue))
	for _, id := range queue {
		seenObject[id] = true
	}
	seenTask := make(map[TaskID]bool)
	var failed []TaskID
	for len(queue) > 0 {
		oid := queue[0]
		queue = queue[1:]
		ob := e.objects[oid]
		if ob == nil || ob.pendingErr == nil {
			continue
		}
		cause := ob.pendingErr
		for _, t := range tasks {
			if t.state != TaskSubmitted || seenTask[t.id] || !taskHasInput(t, oid) {
				continue
			}
			seenTask[t.id] = true
			affected := e.failTaskLocked(t, cause, g)
			failed = append(failed, t.id)
			for _, out := range affected {
				if !seenObject[out] {
					seenObject[out] = true
					queue = append(queue, out)
				}
			}
		}
	}
	return uniqueSortedTaskIDs(failed)
}

func (e *Engine) sortedTasksLocked() []*taskState {
	out := make([]*taskState, 0, len(e.tasks))
	for _, t := range e.tasks {
		out = append(out, t)
	}
	sort.Slice(out, func(i, j int) bool { return out[i].seq < out[j].seq })
	return out
}

func taskHasInput(t *taskState, oid ObjectID) bool {
	for _, in := range t.spec.Inputs {
		if in == oid {
			return true
		}
	}
	return false
}

// Task returns a snapshot of one task.
func (e *Engine) Task(taskID TaskID) (TaskInfo, bool) {
	e.mu.Lock()
	defer e.mu.Unlock()
	t := e.tasks[taskID]
	if t == nil {
		return TaskInfo{}, false
	}
	return taskInfo(t, e.lineageEntries[t.id] != nil), true
}

func taskInfo(t *taskState, lineageRetained bool) TaskInfo {
	return TaskInfo{
		ID:              t.id,
		Owner:           t.owner,
		Spec:            cloneTaskSpec(t.spec),
		State:           t.state,
		Err:             t.err,
		Retries:         t.retries,
		Attempts:        t.attempts,
		LineageRetained: lineageRetained,
		LineageTrimmed:  t.lineageTrimmed,
	}
}

func cloneTaskSpec(spec TaskSpec) TaskSpec {
	spec.Inputs = append([]ObjectID(nil), spec.Inputs...)
	spec.Outputs = append([]ObjectID(nil), spec.Outputs...)
	if spec.OutputSizes != nil {
		sizes := make(map[ObjectID]int64, len(spec.OutputSizes))
		for id, size := range spec.OutputSizes {
			sizes[id] = size
		}
		spec.OutputSizes = sizes
	}
	return spec
}
