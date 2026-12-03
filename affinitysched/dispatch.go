package affinitysched

import (
	"container/heap"
	"sort"
)

// schedulePass performs one idle scheduling round and reports whether any
// observable scheduling movement happened.
func (s *Scheduler) schedulePass() bool {
	progress := false
	if s.config.EnableStealing && s.stealPass() {
		progress = true
	}

	// Local dispatch: free nodes first drain their own affinity buffers.
	// Pressured nodes only run downstream releasers (DFS backpressure).
	for _, n := range s.orderedNodes {
		if !s.freeNode(n) {
			continue
		}
		if s.pressured(n) {
			s.stats.BackpressureEvents++
			s.emit(Event{Kind: EventBackpressure, Time: dur(s.now), NodeID: n.spec.ID, Detail: "high-watermark: parent dispatch suspended"})
			s.startReleaseCandidate(n, &progress)
			continue
		}
		if idx := s.firstEligibleQueued(n); idx >= 0 {
			t := n.queue[idx]
			n.queue = append(n.queue[:idx], n.queue[idx+1:]...)
			t.queuedNode = ""
			s.startTask(t, n)
			progress = true
			continue
		}
	}

	// Global placement of newly ready tasks.
	pending := make([]*taskState, 0, s.ready.Len())
	for s.ready.Len() > 0 {
		pending = append(pending, heap.Pop(&s.ready).(*taskState))
	}
	for _, t := range pending {
		if s.placeGlobally(t) {
			progress = true
			continue
		}
		heap.Push(&s.ready, t)
	}
	return progress
}

func (s *Scheduler) startReleaseCandidate(n *nodeState, progress *bool) {
	t := s.pickReleaseCandidate(n)
	if t == nil {
		return
	}
	s.removeFromLocation(t)
	s.startTask(t, n)
	*progress = true
}

// placeGlobally decides the destination of a globally ready task. It returns
// false when the task must remain ready for a later round.
func (s *Scheduler) placeGlobally(t *taskState) bool {
	candidates := s.candidateOrder(t)

	var freeEligible []*nodeState
	for _, n := range candidates {
		if s.freeNode(n) && s.eligible(t, n) {
			freeEligible = append(freeEligible, n)
		}
	}

	preferred := s.zeroCostNode(t, candidates)

	if len(freeEligible) > 0 {
		best := freeEligible[0]
		if s.transferCost(t, best) == 0 {
			s.startTask(t, best)
			return true
		}
		// A remote start is required. Soft affinity may defer it briefly.
		if s.config.Policy == PolicyWait && preferred != nil && s.withinWaitWindow(t) {
			return false
		}
		s.startTask(t, best)
		return true
	}

	// No free eligible slot: honor a soft-affinity wait window, otherwise
	// buffer on the cheapest eligible node with remaining queue capacity.
	if s.config.Policy == PolicyWait && preferred != nil && s.withinWaitWindow(t) {
		return false
	}
	for _, n := range candidates {
		if !s.eligible(t, n) {
			continue
		}
		if s.config.Policy == PolicyNearest && s.transferCost(t, n) > 0 {
			continue
		}
		if len(n.queue) < s.config.MaxQueuePerNode {
			s.enqueue(t, n)
			return true
		}
	}
	return false
}

func (s *Scheduler) withinWaitWindow(t *taskState) bool {
	if !t.waitNotified {
		t.waitDeadline = s.now + int64(s.config.AffinityWait)
		t.waitNotified = true
		s.stats.SoftWaits++
		s.emit(Event{Kind: EventSoftWait, Time: dur(s.now), TaskID: t.spec.ID, Detail: "awaiting affinity node"})
	}
	return s.now < t.waitDeadline
}

func (s *Scheduler) zeroCostNode(t *taskState, candidates []*nodeState) *nodeState {
	for _, n := range candidates {
		if s.transferCost(t, n) == 0 {
			return n
		}
	}
	return nil
}

func (s *Scheduler) enqueue(t *taskState, n *nodeState) {
	t.status = stQueued
	t.queuedNode = n.spec.ID
	n.queue = append(n.queue, t)
}

func (s *Scheduler) firstEligibleQueued(n *nodeState) int {
	for i, t := range n.queue {
		if s.eligible(t, n) {
			return i
		}
	}
	return -1
}

// pickReleaseCandidate finds the best consumer that immediately reclaims
// retained memory on pressured node n, searching both its local buffer and
// the global ready pool.
func (s *Scheduler) pickReleaseCandidate(n *nodeState) *taskState {
	var best *taskState
	consider := func(t *taskState) {
		if !s.eligible(t, n) {
			return
		}
		if best == nil || s.releaseLess(t, best) {
			best = t
		}
	}
	for _, t := range n.queue {
		consider(t)
	}
	for _, t := range s.ready {
		consider(t)
	}
	return best
}

// releaseLess reports whether a should run before b under the release policy.
func (s *Scheduler) releaseLess(a, b *taskState) bool {
	if s.config.Release == ReleaseDFS {
		pa, pb := s.pressureScore(a), s.pressureScore(b)
		if pa != pb {
			return pa > pb
		}
	}
	if a.readyAt != b.readyAt {
		return a.readyAt < b.readyAt
	}
	if a.seq != b.seq {
		return a.seq < b.seq
	}
	return a.spec.ID < b.spec.ID
}

func (s *Scheduler) removeFromLocation(t *taskState) {
	switch t.status {
	case stReady:
		s.removeReady(t)
	case stQueued:
		n := s.nodes[t.queuedNode]
		idx := -1
		for i, qt := range n.queue {
			if qt == t {
				idx = i
				break
			}
		}
		if idx >= 0 {
			n.queue = append(n.queue[:idx], n.queue[idx+1:]...)
		}
		t.queuedNode = ""
	}
}

// stealPass lets every idle node steal one unlocked task from the tail of the
// most loaded victim, subject to the queue-length and load-gap thresholds.
func (s *Scheduler) stealPass() bool {
	progress := false
	for _, thief := range s.orderedNodes {
		if thief.running != nil || len(thief.queue) > 0 {
			continue
		}
		victims := append([]*nodeState(nil), s.orderedNodes...)
		sort.SliceStable(victims, func(i, j int) bool {
			if len(victims[i].queue) != len(victims[j].queue) {
				return len(victims[i].queue) > len(victims[j].queue)
			}
			return victims[i].spec.ID < victims[j].spec.ID
		})
		for _, victim := range victims {
			if victim == thief {
				continue
			}
			if len(victim.queue) < s.config.StealQueueThreshold {
				continue
			}
			if len(victim.queue)-len(thief.queue) < s.config.StealLoadGap {
				continue
			}
			idx := -1
			for i := len(victim.queue) - 1; i >= 0; i-- {
				t := victim.queue[i]
				if t.spec.LockedNode == "" && s.eligible(t, thief) {
					idx = i
					break
				}
			}
			if idx < 0 {
				continue
			}
			t := victim.queue[idx]
			victim.queue = append(victim.queue[:idx], victim.queue[idx+1:]...)
			t.queuedNode = ""
			s.enqueue(t, thief)
			s.stats.Steals++
			s.emit(Event{Kind: EventSteal, Time: dur(s.now), TaskID: t.spec.ID, NodeID: thief.spec.ID, FromNode: victim.spec.ID})
			progress = true
			break
		}
	}
	return progress
}

// forceExpireWaits ends every open soft-affinity window so blocked tasks can
// be placed remotely. It reports whether any window was open.
func (s *Scheduler) forceExpireWaits() bool {
	changed := false
	for _, t := range s.ready {
		if t.waitNotified && s.now < t.waitDeadline {
			t.waitDeadline = s.now
			changed = true
		}
	}
	for _, n := range s.orderedNodes {
		for _, t := range n.queue {
			if t.waitNotified && s.now < t.waitDeadline {
				t.waitDeadline = s.now
				changed = true
			}
		}
	}
	return changed
}

// spillOne evicts the largest retained output on the most loaded node. It is
// the last-resort liveness valve and reports whether an output was spilled.
func (s *Scheduler) spillOne() bool {
	var victim *taskState
	var victimNode *nodeState
	for _, n := range s.orderedNodes {
		for _, t := range s.orderedTasks {
			if t.status != stDone || t.spilled || t.retainNode != n.spec.ID || t.spec.OutputBytes <= 0 {
				continue
			}
			if victim == nil ||
				n.resident > victimNode.resident ||
				(n.resident == victimNode.resident && t.spec.OutputBytes > victim.spec.OutputBytes) ||
				(n.resident == victimNode.resident && t.spec.OutputBytes == victim.spec.OutputBytes && t.spec.ID < victim.spec.ID) {
				victim = t
				victimNode = n
			}
		}
	}
	if victim == nil {
		return false
	}
	victim.spilled = true
	victimNode.resident -= victim.spec.OutputBytes
	s.stats.TasksSpilled++
	s.emit(Event{Kind: EventSpill, Time: dur(s.now), TaskID: victim.spec.ID, NodeID: victimNode.spec.ID, Bytes: victim.spec.OutputBytes, Detail: "spill-to-disk"})
	return true
}
