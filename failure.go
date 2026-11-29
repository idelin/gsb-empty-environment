package ownership

import (
	"fmt"
	"sort"
)

// FailNode marks a node dead, removes all of its replicas, releases refs held by
// the node, propagates OwnerDiedError to dependent tasks, and (when auto-plan is
// enabled) builds reconstruction plans for recoverable lost objects.
func (e *Engine) FailNode(id NodeID) (*FailureReport, error) {
	e.mu.Lock()
	defer e.mu.Unlock()

	n := e.nodes[id]
	if n == nil {
		return nil, fmt.Errorf("%w: %s", ErrNodeNotFound, id)
	}
	if !n.alive {
		return nil, fmt.Errorf("%w: %s", ErrNodeDead, id)
	}
	n.alive = false
	report := &FailureReport{
		Node:       id,
		Plans:      make(map[ObjectID]*ReconstructionPlan),
		PlanErrors: make(map[ObjectID]error),
	}
	g := &gcQueue{e: e}

	replicaIDs := make([]ObjectID, 0, len(n.replicas))
	for oid := range n.replicas {
		replicaIDs = append(replicaIDs, oid)
	}
	sort.Slice(replicaIDs, func(i, j int) bool { return replicaIDs[i] < replicaIDs[j] })

	// Owner death must be recorded before GC so downstream consumers observe a
	// stable OwnerDiedError rather than a collected object.
	owned := make([]*objectState, 0)
	for _, ob := range e.objects {
		if ob.owner == id && ob.alive {
			owned = append(owned, ob)
		}
	}
	sort.Slice(owned, func(i, j int) bool { return owned[i].seq < owned[j].seq })
	var fatalQueue []ObjectID
	for _, ob := range owned {
		ob.ownerDied = true
		ob.pending = false
		ob.lost = true
		err := &OwnerDiedError{Object: ob.id, Owner: id, Detail: "owner node failed"}
		ob.pendingErr = err
		e.removeAllReplicasLocked(ob, false)
		e.detachOutputEntryLocked(ob, g)
		e.removeAllNestedLocked(ob, g)
		report.OwnerLostObjects = append(report.OwnerLostObjects, ob.id)
		fatalQueue = append(fatalQueue, ob.id)
	}

	// Release local refs and borrows held by the failed node.
	var localRefs []*LocalRef
	var borrows []*BorrowToken
	for _, ob := range e.objects {
		if !ob.alive {
			continue
		}
		for _, ref := range ob.local {
			if ref.Holder == id {
				localRefs = append(localRefs, ref)
			}
		}
		for _, token := range ob.borrows {
			if token.Borrower == id {
				borrows = append(borrows, token)
			}
		}
	}
	for _, ref := range localRefs {
		_ = e.releaseLocalLocked(ref, g)
	}
	for _, token := range borrows {
		token.active = false
		if ob := e.objects[token.Object]; ob != nil && ob.alive {
			delete(ob.borrows, token.id)
			e.decRefLocked(ob, RefBorrowed, g)
		}
	}

	// Remove replicas hosted on the failed node.
	for _, oid := range replicaIDs {
		ob := e.objects[oid]
		if ob == nil {
			continue
		}
		e.removeReplicaLocked(ob, n, false)
	}
	n.used = 0

	// Tasks owned by the failed node can never finish.
	var initialFailures []ObjectID
	for _, t := range e.sortedTasksLocked() {
		if t.state != TaskSubmitted || t.owner != id {
			continue
		}
		err := &OwnerDiedError{Owner: id, Task: t.id, Detail: "task owner node failed"}
		affected := e.failTaskLocked(t, err, g)
		initialFailures = append(initialFailures, affected...)
	}
	initialFailures = append(initialFailures, fatalQueue...)
	failedTasks := e.propagateFailuresLocked(initialFailures, g)
	g.run()

	// Any object whose last replica lived on the failed node is now lost, unless
	// its owner also died.
	lost := make([]ObjectID, 0)
	for _, oid := range replicaIDs {
		ob := e.objects[oid]
		if ob == nil || !ob.alive || ob.ownerDied {
			continue
		}
		if len(ob.locations) == 0 {
			ob.lost = true
			lost = append(lost, oid)
		}
	}
	sort.Slice(lost, func(i, j int) bool {
		a, b := e.objects[lost[i]], e.objects[lost[j]]
		if a == nil || b == nil {
			return lost[i] < lost[j]
		}
		return a.seq < b.seq
	})
	report.LostObjects = append(report.LostObjects, lost...)

	if e.autoPlan {
		for _, oid := range lost {
			ob := e.objects[oid]
			if ob == nil || !ob.alive {
				continue
			}
			if ob.pendingErr != nil {
				report.PlanErrors[oid] = ob.pendingErr
				continue
			}
			plan, err := e.planReconstructionLocked(oid)
			if err != nil {
				report.PlanErrors[oid] = err
				ob.pendingErr = err
				more := e.propagateFailuresLocked([]ObjectID{oid}, g)
				failedTasks = append(failedTasks, more...)
				continue
			}
			report.Plans[oid] = plan
		}
		g.run()
	}

	report.FailedTasks = uniqueSortedTaskIDs(failedTasks)
	report.Collected = append([]ObjectID(nil), g.collected...)
	return report, nil
}
