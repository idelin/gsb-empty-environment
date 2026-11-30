package mglock

// Acquire requests mode mode on res, blocking until the lock is granted, the
// transaction is wounded while waiting, or an error occurs.
//
// If the transaction already holds a lock on res the request is treated as a
// lock conversion (for example holding S and requesting X), and conversion
// requests are queued ahead of ordinary external waiters.
func (m *Manager) Acquire(txn *Transaction, res Resource, mode Mode) error {
	return m.request(txn, res, mode)
}

// Upgrade explicitly converts the lock the transaction already holds on res
// into mode. It behaves like Acquire for an already-held resource but fails
// with ErrNotHeld when the transaction has no lock there. Upgrade requests are
// always placed at the front of the wait queue (behind earlier upgrades), so
// they are never starved by newly arriving external requests.
func (m *Manager) Upgrade(txn *Transaction, res Resource, mode Mode) error {
	m.mu.Lock()
	switch txn.state {
	case Wounded:
		m.mu.Unlock()
		return ErrTxnWounded
	case Committed, Aborted:
		m.mu.Unlock()
		return ErrTxnFinished
	}
	_, err := m.nodeFor(res)
	if err == nil {
		if _, ok := txn.held[res.Name]; !ok {
			err = ErrNotHeld
		}
	}
	m.mu.Unlock()
	if err != nil {
		return err
	}
	return m.request(txn, res, mode)
}

// request implements the shared Acquire/Upgrade path.
func (m *Manager) request(txn *Transaction, res Resource, mode Mode) error {
	m.mu.Lock()

	node, err := m.nodeFor(res)
	if err != nil {
		m.mu.Unlock()
		return err
	}

	// A wounded or finished transaction can never acquire or upgrade, even
	// if it still appears to hold the target resource.
	switch txn.state {
	case Wounded:
		m.mu.Unlock()
		return ErrTxnWounded
	case Committed, Aborted:
		m.mu.Unlock()
		return ErrTxnFinished
	}

	held, alreadyHeld := txn.held[res.Name]
	upgrade := alreadyHeld
	if alreadyHeld {
		// Re-requesting the same mode or a mode subsumed by the held one is
		// a no-op (the composition result equals the current lock).
		if composed, ok := Convert(held, mode); ok && composed == held {
			m.mu.Unlock()
			return nil
		}
		if composed, ok := Convert(held, mode); ok {
			// Pure composition achievable without moving external holders
			// (e.g. S + IX -> SIX): strengthen the requested mode and let
			// the normal grant path install it while keeping queue rules.
			mode = composed
		}
	} else if err := m.checkHierarchy(txn, node, mode); err != nil {
		// Descendant locking requires proper intention locks on every
		// ancestor, validated before the request is ever queued.
		m.mu.Unlock()
		return err
	}

	req := &waitRequest{
		txn:     txn,
		mode:    mode,
		upgrade: upgrade,
		notify:  make(chan error, 1),
	}
	m.enqueue(node, req)
	m.processNode(node)
	m.mu.Unlock()

	err = <-req.notify

	m.mu.Lock()
	if err == nil && !req.done {
		// Defensive: only an explicit grant marks success.
		err = ErrTxnWounded
	}
	m.mu.Unlock()
	return err
}

// enqueue appends req to node's wait queue. Upgrade requests jump to the
// front (immediately after any earlier queued upgrades); ordinary requests are
// inserted in ascending timestamp order so younger waiters never overtake
// older ones and starvation is impossible.
// The caller holds m.mu.
func (m *Manager) enqueue(node *resourceNode, req *waitRequest) {
	if req.upgrade {
		pos := 0
		for pos < len(node.waiters) && node.waiters[pos].upgrade {
			pos++
		}
		node.waiters = append(node.waiters, nil)
		copy(node.waiters[pos+1:], node.waiters[pos:])
		node.waiters[pos] = req
		return
	}
	pos := 0
	for pos < len(node.waiters) {
		cur := node.waiters[pos]
		// Upgrades keep their front position; among ordinary waiters the
		// queue stays ordered by ascending timestamp.
		if !cur.upgrade && cur.txn.ts > req.txn.ts {
			break
		}
		pos++
	}
	node.waiters = append(node.waiters, nil)
	copy(node.waiters[pos+1:], node.waiters[pos:])
	node.waiters[pos] = req
}
