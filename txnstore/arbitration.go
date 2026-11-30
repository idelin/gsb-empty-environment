package txnstore

import (
	"context"
	"sort"
)

// pushOutcome classifies the result of a Push request against the owner of
// an intent.
type pushOutcome int

const (
	pushWaited   pushOutcome = iota // edge registered; caller blocked
	pushPushed                      // owner's write timestamp moved forward
	pushResolved                    // owner finalized; intent can be retried
	pushAborted                     // the requesting txn was killed by deadlock
)

// arbitrateLocked resolves a conflict where pusher (reader or writer) needs
// a key locked by owner. It implements priority-based Push rules:
//
//   - a strictly higher-priority pusher pushes the owner's commit/write
//     timestamp forward, unless the push is unsafe (the owner already read
//     the conflicting key, or it is STAGING), in which case the owner is
//     aborted;
//   - an equal- or lower-priority pusher waits, registering a directed
//     wait-for edge pusher -> owner;
//   - after registering an edge the wait-for graph is checked for cycles
//     and the lowest-priority transaction on the cycle (smallest TxnID on
//     priority ties) is deterministically aborted.
func (e *Engine) arbitrateLocked(ctx context.Context, pusher, owner *Transaction, key string) error {
	for {
		// Drop edges registered during a previous iteration so cycle
		// detection only considers the current conflict.
		e.removeIncomingWaitEdgesLocked(pusher.id)

		if err := pusher.checkActiveLocked(); err != nil {
			return err
		}

		// The owner may have finalized while the pusher was waiting.
		if owner.status == COMMITTED || owner.status == ABORTED {
			return nil
		}

		// The contested intent may have been removed by a finalized owner.
		if intent, ok := e.intents[key]; !ok || intent.TxnID != owner.id {
			return nil
		}

		if pusher.priority > owner.priority {
			if owner.status == STAGING || owner.readSetContains(key) {
				reason := "owner already read conflicting key"
				if owner.status == STAGING {
					reason = "owner is STAGING and cannot be pushed"
				}
				e.abortLocked(owner, newPushAbortError(pusher, owner, key, reason))
				e.wakeAllLocked()
				continue
			}
			// Safe push: move the provisional write timestamp past the
			// pusher's read timestamp so the owner can no longer write
			// beneath it. The owner's snapshot readTS is untouched; its
			// provisional write timestamp is what gets pushed.
			if pusher.readTS.Compare(owner.writeTS) >= 0 {
				owner.writeTS = pusher.readTS
			}
		}

		e.addWaitEdgeLocked(pusher.id, owner.id)
		if victim := e.detectCycleLocked(pusher.id); victim != nil {
			if victim.id == pusher.id {
				return e.abortLocked(pusher, newDeadlockError(victim.id))
			}
			e.abortLocked(victim, newDeadlockError(victim.id))
			e.wakeAllLocked()
			if pusher.status == ABORTED {
				return pusher.checkActiveLocked()
			}
			continue
		}

		if err := e.waitOnLocked(ctx, pusher); err != nil {
			return err
		}
	}
}

func (t *Transaction) readSetContains(key string) bool {
	_, ok := t.readSet[key]
	return ok
}

func (e *Engine) addWaitEdgeLocked(from, to TxnID) {
	edges := e.waitFor[from]
	if edges == nil {
		edges = make(map[TxnID]struct{})
		e.waitFor[from] = edges
	}
	edges[to] = struct{}{}
}

func (e *Engine) removeIncomingWaitEdgesLocked(from TxnID) {
	delete(e.waitFor, from)
}

// detectCycleLocked runs a DFS from start over the wait-for graph and, when
// a back edge closes a cycle, returns every transaction participating in
// that cycle so the caller can choose a deterministic victim.
func (e *Engine) detectCycleLocked(start TxnID) *Transaction {
	color := make(map[TxnID]int)
	var stack []TxnID
	onStack := make(map[TxnID]int)

	var dfs func(node TxnID) []TxnID
	dfs = func(node TxnID) []TxnID {
		color[node] = 1
		onStack[node] = len(stack)
		stack = append(stack, node)

		neighbors := sortedNeighbors(e.waitFor[node])
		for _, next := range neighbors {
			if color[next] == 0 {
				if cycle := dfs(next); cycle != nil {
					return cycle
				}
				continue
			}
			if color[next] == 1 {
				idx := onStack[next]
				cycle := append([]TxnID(nil), stack[idx:]...)
				return cycle
			}
		}

		stack = stack[:len(stack)-1]
		delete(onStack, node)
		color[node] = 2
		return nil
	}

	cycle := dfs(start)
	if cycle == nil {
		return nil
	}

	victimID := cycle[0]
	victim := e.txns[victimID]
	for _, id := range cycle[1:] {
		candidate := e.txns[id]
		if candidate == nil {
			continue
		}
		if candidate.priority < victim.priority ||
			(candidate.priority == victim.priority && id < victimID) {
			victim = candidate
			victimID = id
		}
	}
	return victim
}

func sortedNeighbors(edges map[TxnID]struct{}) []TxnID {
	out := make([]TxnID, 0, len(edges))
	for id := range edges {
		out = append(out, id)
	}
	sort.Slice(out, func(i, j int) bool { return out[i] < out[j] })
	return out
}

// abortLocked finalizes txn as ABORTED with cause, drops its intents and
// removes its outgoing wait-for edges. Incoming edges from live waiters are
// retained: those waiters wake up, observe the finalized record and clean
// their own edges up.
func (e *Engine) abortLocked(txn *Transaction, cause error) error {
	if txn.status == ABORTED {
		return txn.checkActiveLocked()
	}
	txn.status = ABORTED
	txn.abortErr = cause

	for key, intent := range e.intents {
		if intent.TxnID == txn.id {
			delete(e.intents, key)
		}
	}
	delete(e.waitFor, txn.id)
	return txn.checkActiveLocked()
}
