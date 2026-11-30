package mglock

// processNode walks the wait queue from the front and grants every request
// that is currently compatible, never skipping a blocked head request.
// Blocked requests are arbitrated with Wound-Wait: an older requester wounds
// all younger conflicting holders (full lock rollback + cascade wakeup),
// while a younger requester simply keeps waiting.
// The caller holds m.mu.
func (m *Manager) processNode(node *resourceNode) {
	for len(node.waiters) > 0 {
		req := node.waiters[0]

		// Wounded/finished waiters can never be granted: remove and signal.
		if req.txn.state != Active {
			node.waiters = node.waiters[1:]
			req.done = false
			signal(req, ErrTxnWounded)
			continue
		}

		// Phase 1: upgrade-vs-upgrade arbitration. When two holders of a
		// shared lock both queue an exclusive upgrade, each is simultaneously
		// a holder and a waiter; comparing only against granted holders would
		// make each wait forever on the other (a circular wait). Resolve the
		// pair purely by timestamp, regardless of queue position: the older
		// upgrader wins, the younger head upgrader wounds itself away.
		if req.upgrade {
			older, younger := m.splitUpgraders(node, req)
			if older != nil {
				// A co-upgrader is older: this request loses. Wound the
				// requesting transaction and let the cascade reprocess.
				m.wound(req.txn)
				return
			}
			for _, victim := range younger {
				m.wound(victim)
			}
		}

		// Phase 2: ordinary holder arbitration under asymmetric Wound-Wait.
		conflicts := m.conflictingHolders(node, req)
		if len(conflicts) == 0 {
			node.waiters = node.waiters[1:]
			m.grant(node, req)
			continue
		}
		for _, holder := range conflicts {
			if holder.ts < req.txn.ts {
				// Younger requester facing an older holder: wait without
				// wounding anyone, keeping strict queue position.
				return
			}
		}
		// Older requester facing only younger holders: wound them all. The
		// cascade reprocesses this node and re-evaluates the head request.
		for _, holder := range conflicts {
			m.wound(holder)
		}
		return
	}
}

// splitUpgraders partitions the other queued upgraders on node into the
// single older one (if any) and the younger ones relative to req. At most one
// older upgrader can exist because timestamps are unique. The caller holds
// m.mu.
func (m *Manager) splitUpgraders(node *resourceNode, req *waitRequest) (older *Transaction, younger []*Transaction) {
	for _, other := range node.waiters[1:] {
		if !other.upgrade || other.txn == req.txn {
			continue
		}
		if other.txn.ts < req.txn.ts {
			older = other.txn
		} else {
			younger = append(younger, other.txn)
		}
	}
	return older, younger
}

// conflictingHolders returns the external (other-transaction) holders whose
// granted mode conflicts with req's requested mode. The caller holds m.mu.
func (m *Manager) conflictingHolders(node *resourceNode, req *waitRequest) []*Transaction {
	var conflicts []*Transaction
	for holder, heldMode := range node.holders {
		if holder == req.txn {
			continue
		}
		if !Compatible(req.mode, heldMode) {
			conflicts = append(conflicts, holder)
		}
	}
	return conflicts
}

// grant installs req's mode on node and wakes its goroutine. Composition with
// the transaction's existing mode (the conversion-table case such as
// S + IX -> SIX) is applied here. The caller holds m.mu.
func (m *Manager) grant(node *resourceNode, req *waitRequest) {
	mode := req.mode
	if held, ok := node.holders[req.txn]; ok {
		if composed, ok := Convert(held, mode); ok {
			mode = composed
		}
	}
	node.holders[req.txn] = mode
	req.txn.held[node.res.Name] = mode
	req.done = true
	signal(req, nil)
}

// signal delivers err to a parked request. Channels are buffered and every
// request is signalled at most once, so the call never blocks.
// The caller holds m.mu.
func signal(req *waitRequest, err error) {
	req.notify <- err
}

// wound aborts victim: it marks the victim WOUNDED, releases every lock the
// victim holds at every hierarchy level, fails every request the victim has
// queued anywhere, and cascades queue reprocessing on all affected resources
// so newly compatible waiters are woken immediately. The caller holds m.mu.
func (m *Manager) wound(victim *Transaction) {
	if victim.state != Active {
		return
	}
	victim.state = Wounded

	affected := make(map[*resourceNode]struct{})
	for name := range victim.held {
		node := m.nodes[name]
		delete(node.holders, victim)
		delete(victim.held, name)
		affected[node] = struct{}{}
	}

	// Fail and dequeue everything the victim is still waiting for.
	for _, node := range m.nodes {
		filtered := make([]*waitRequest, 0, len(node.waiters))
		for _, req := range node.waiters {
			if req.txn == victim {
				req.done = false
				signal(req, ErrTxnWounded)
				affected[node] = struct{}{}
				continue
			}
			filtered = append(filtered, req)
		}
		node.waiters = filtered
	}

	// Cascade: reprocess every resource whose holder set or queue changed.
	for node := range affected {
		m.processNode(node)
	}
}
