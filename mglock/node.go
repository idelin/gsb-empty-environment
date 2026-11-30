package mglock

// nodeFor returns the node for res, creating and validating it on first use.
// The caller must hold m.mu.
func (m *Manager) nodeFor(res Resource) (*resourceNode, error) {
	if res.Level > Row || res.Name == "" {
		return nil, ErrInvalidResource
	}
	if node, ok := m.nodes[res.Name]; ok {
		if node.res.Level != res.Level || node.res.Parent != res.Parent {
			return nil, ErrInvalidResource
		}
		return node, nil
	}
	if res.Level != Database && res.Parent == "" {
		return nil, ErrInvalidResource
	}
	if res.Level != Database {
		parent, ok := m.nodes[res.Parent]
		if !ok || parent.res.Level != res.Level-1 {
			return nil, ErrInvalidResource
		}
	}
	node := &resourceNode{
		res:     res,
		holders: make(map[*Transaction]Mode),
	}
	m.nodes[res.Name] = node
	return node, nil
}

// checkHierarchy verifies that txn holds a strong enough intention lock on
// every ancestor of node for a request of mode want. The caller holds m.mu.
func (m *Manager) checkHierarchy(txn *Transaction, node *resourceNode, want Mode) error {
	need := intentionMode(want)
	parentName := node.res.Parent
	for parentName != "" {
		parent := m.nodes[parentName]
		held, ok := txn.held[parentName]
		if !ok {
			return ErrHierarchy
		}
		if !intentionSatisfied(held, need) {
			return ErrHierarchy
		}
		parentName = parent.res.Parent
	}
	return nil
}

// hasDescendantLock reports whether txn still locks any descendant of node by
// walking each held resource's parent chain. The caller holds m.mu.
func (m *Manager) hasDescendantLock(txn *Transaction, node *resourceNode) bool {
	for name := range txn.held {
		if name == node.res.Name {
			continue
		}
		other, ok := m.nodes[name]
		if !ok {
			continue
		}
		parentName := other.res.Parent
		for parentName != "" {
			if parentName == node.res.Name {
				return true
			}
			parentName = m.nodes[parentName].res.Parent
		}
	}
	return false
}
