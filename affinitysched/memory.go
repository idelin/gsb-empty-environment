package affinitysched

import (
	"container/heap"
	"time"
)

// releasableNow estimates how much retained memory on n will be reclaimed when
// t starts: every already-completed upstream output whose reference count
// drops to zero by this start.
func (s *Scheduler) releasableNow(t *taskState, n *nodeState) int64 {
	var released int64
	for _, depID := range t.spec.DependsOn {
		dep := s.tasks[depID]
		if dep.status != stDone || dep.retainNode != n.spec.ID || dep.spilled {
			continue
		}
		if dep.retainRefs == 1 {
			released += dep.spec.OutputBytes
		}
	}
	return released
}

// eligible applies the hard gates: pinning and capability, the hard memory
// quota after reclaiming consumed intermediates, and the high-watermark
// backpressure gate. While pressured, only consumers that release retained
// local intermediates may start; new parent work is suspended.
func (s *Scheduler) eligible(t *taskState, n *nodeState) bool {
	if !s.structurallyEligible(t, n) {
		return false
	}
	released := s.releasableNow(t, n)
	// The hard gate must cover both the transient footprint and the retained
	// output left behind when the task completes.
	projected := n.resident - released + t.spec.EstMemory + t.spec.OutputBytes
	if projected > n.spec.MemoryLimit {
		return false
	}
	if s.pressured(n) {
		return released > 0
	}
	return true
}

// startTask launches t on n, charges memory, emits transfer events for every
// non-local input and releases consumed intermediate outputs.
func (s *Scheduler) startTask(t *taskState, n *nodeState) {
	for _, in := range t.spec.Inputs {
		local := false
		for _, nodeID := range in.Affinity {
			if nodeID == n.spec.ID {
				local = true
				break
			}
		}
		if !local {
			s.stats.RemoteReads++
			s.stats.RemoteBytes += in.Size
			s.emit(Event{Kind: EventRemoteRead, Time: dur(s.now), TaskID: t.spec.ID, NodeID: n.spec.ID, Bytes: in.Size, Detail: "shard:" + in.ShardID})
		}
	}

	var released int64
	for _, depID := range t.spec.DependsOn {
		dep := s.tasks[depID]
		if dep.spilled || dep.retainNode != n.spec.ID {
			s.stats.RemoteReads++
			s.stats.RemoteBytes += dep.spec.OutputBytes
			detail := "output:" + dep.spec.ID
			if dep.spilled {
				detail += ":spilled"
			}
			s.emit(Event{Kind: EventRemoteRead, Time: dur(s.now), TaskID: t.spec.ID, NodeID: n.spec.ID, FromNode: dep.retainNode, Bytes: dep.spec.OutputBytes, Detail: detail})
		} else {
			dep.retainRefs--
		}
		if !dep.spilled && dep.retainNode == n.spec.ID && dep.retainRefs == 0 {
			released += dep.spec.OutputBytes
			dep.retainNode = ""
		}
	}

	n.resident = n.resident - released + t.spec.EstMemory
	if n.resident > s.stats.MaxResident[n.spec.ID] {
		s.stats.MaxResident[n.spec.ID] = n.resident
	}

	t.status = stRunning
	t.node = n.spec.ID
	t.queuedNode = ""
	t.start = s.now
	t.finish = s.now + int64(t.spec.RunDuration)
	n.running = t
	s.stats.NodeTaskStarts[n.spec.ID]++
	heap.Push(&s.running, t)

	s.emit(Event{Kind: EventTaskStarted, Time: dur(s.now), TaskID: t.spec.ID, NodeID: n.spec.ID, Bytes: t.spec.EstMemory})
}

// finishTask completes t, replacing its transient footprint with the retained
// output (if any) and unblocking dependents whose dependency count hit zero.
func (s *Scheduler) finishTask(t *taskState) {
	n := s.nodes[t.node]
	n.resident += t.spec.OutputBytes - t.spec.EstMemory
	if n.resident < 0 {
		n.resident = 0
	}
	if n.resident > s.stats.MaxResident[n.spec.ID] {
		s.stats.MaxResident[n.spec.ID] = n.resident
	}
	n.running = nil
	t.status = stDone
	s.stats.TasksCompleted++
	if t.spec.OutputBytes > 0 {
		t.retainNode = n.spec.ID
	} else {
		t.retainNode = ""
	}
	s.finished++
	s.emit(Event{Kind: EventTaskFinished, Time: dur(s.now), TaskID: t.spec.ID, NodeID: n.spec.ID, Bytes: t.spec.OutputBytes})

	for _, d := range t.dependents {
		if d.remaining > 0 {
			d.remaining--
		}
		if d.remaining == 0 && d.status == stWaiting {
			s.markReady(d)
		}
	}
}

// nextWaitDeadline returns the earliest still-open soft-affinity deadline.
func (s *Scheduler) nextWaitDeadline() (int64, bool) {
	var deadline int64
	found := false
	consider := func(t *taskState) {
		if !t.waitNotified || s.now >= t.waitDeadline {
			return
		}
		if !found || t.waitDeadline < deadline {
			deadline = t.waitDeadline
			found = true
		}
	}
	for _, t := range s.ready {
		consider(t)
	}
	for _, n := range s.orderedNodes {
		for _, t := range n.queue {
			consider(t)
		}
	}
	return deadline, found
}

// advance moves logical time to the next task completion, or to an earlier
// soft-affinity deadline so that an expired window can trigger re-dispatch.
func (s *Scheduler) advance() {
	if len(s.running) == 0 {
		return
	}
	next := s.running[0].finish
	if deadline, ok := s.nextWaitDeadline(); ok && deadline < next {
		s.now = deadline
		return
	}
	s.now = next
	for len(s.running) > 0 && s.running[0].finish == next {
		t := heap.Pop(&s.running).(*taskState)
		s.finishTask(t)
	}
}

func dur(ns int64) time.Duration {
	return time.Duration(ns)
}
