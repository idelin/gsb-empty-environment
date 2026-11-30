package mglock

import "sort"

// Release unlocks res for txn. It enforces the strict bottom-up rule: a lock
// may only be released when the transaction holds no lock on any descendant
// resource, otherwise ErrDescendantLocks is returned and nothing is released.
func (m *Manager) Release(txn *Transaction, res Resource) error {
	m.mu.Lock()
	defer m.mu.Unlock()

	if txn.state != Active {
		if txn.state == Wounded {
			return ErrTxnWounded
		}
		return ErrTxnFinished
	}
	node, err := m.nodeFor(res)
	if err != nil {
		return err
	}
	if _, ok := txn.held[res.Name]; !ok {
		return ErrNotHeld
	}
	if m.hasDescendantLock(txn, node) {
		return ErrDescendantLocks
	}
	m.unlockOne(txn, node)
	return nil
}

// unlockOne removes txn's lock from node and reprocesses the queue.
// The caller holds m.mu.
func (m *Manager) unlockOne(txn *Transaction, node *resourceNode) {
	if _, ok := node.holders[txn]; !ok {
		return
	}
	delete(node.holders, txn)
	delete(txn.held, node.res.Name)
	m.processNode(node)
}

// Commit releases every lock held by txn in strict bottom-up order and marks
// the transaction Committed. A wounded transaction cannot commit and receives
// ErrTxnWounded; it must call Rollback instead.
func (m *Manager) Commit(txn *Transaction) error {
	m.mu.Lock()
	defer m.mu.Unlock()

	switch txn.state {
	case Wounded:
		return ErrTxnWounded
	case Committed, Aborted:
		return ErrTxnFinished
	}
	m.releaseAllHeld(txn)
	txn.state = Committed
	return nil
}

// Rollback releases every lock held by txn in strict bottom-up order and marks
// the transaction Aborted. It is the only terminal operation available to a
// wounded transaction and is safe to call more than once.
func (m *Manager) Rollback(txn *Transaction) error {
	m.mu.Lock()
	defer m.mu.Unlock()

	if txn.state == Committed || txn.state == Aborted {
		return ErrTxnFinished
	}
	m.releaseAllHeld(txn)
	txn.state = Aborted
	return nil
}

// releaseAllHeld removes all of txn's locks, deepest hierarchy levels first,
// cascading queue reprocessing after each release. The caller holds m.mu.
func (m *Manager) releaseAllHeld(txn *Transaction) {
	names := make([]string, 0, len(txn.held))
	for name := range txn.held {
		names = append(names, name)
	}
	sort.Slice(names, func(i, j int) bool {
		return m.nodes[names[i]].res.Level > m.nodes[names[j]].res.Level
	})
	for _, name := range names {
		if node, ok := m.nodes[name]; ok {
			m.unlockOne(txn, node)
		}
	}
}
