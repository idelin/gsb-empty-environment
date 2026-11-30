package ssilock

import "fmt"

// ReadTuple records a tuple-level SIREAD predicate lock, escalating to a
// page lock (and then a relation lock) when the configured thresholds are
// exceeded. Safe-snapshot transactions allocate nothing and return at once.
func (e *Engine) ReadTuple(t *Transaction, rel RelationID, page PageID, tuple TupleID) error {
	e.mu.Lock()
	defer e.mu.Unlock()
	if err := e.usableLocked(t); err != nil {
		return err
	}
	if t.safeSnapshot {
		return nil
	}
	pk := PageKey{Rel: rel, Page: page}
	if _, ok := t.relLocks[rel]; ok {
		return nil // relation lock already covers this tuple
	}
	if _, ok := t.pageLocks[pk]; ok {
		return nil // page lock already covers this tuple
	}
	tk := TupleKey{Rel: rel, Page: page, Tuple: tuple}
	if _, ok := t.tupleLocks[tk]; ok {
		return nil
	}
	t.tupleLocks[tk] = struct{}{}
	addHolder(e.tupleLocks, tk, t.ID)

	if e.countTupleLocksOnPageLocked(t, pk) > e.cfg.MaxTupleLocksPerPage {
		e.escalateTupleToPageLocked(t, pk)
	}
	return nil
}

// ReadPage records a page-level SIREAD lock, folding any tuple locks the
// transaction holds on that page.
func (e *Engine) ReadPage(t *Transaction, rel RelationID, page PageID) error {
	e.mu.Lock()
	defer e.mu.Unlock()
	if err := e.usableLocked(t); err != nil {
		return err
	}
	if t.safeSnapshot {
		return nil
	}
	if _, ok := t.relLocks[rel]; ok {
		return nil
	}
	pk := PageKey{Rel: rel, Page: page}
	e.addPageLockLocked(t, pk)
	return nil
}

// ReadRelation records a relation-level SIREAD lock, folding every page and
// tuple lock the transaction holds on the relation.
func (e *Engine) ReadRelation(t *Transaction, rel RelationID) error {
	e.mu.Lock()
	defer e.mu.Unlock()
	if err := e.usableLocked(t); err != nil {
		return err
	}
	if t.safeSnapshot {
		return nil
	}
	e.addRelationLockLocked(t, rel)
	return nil
}

func (e *Engine) usableLocked(t *Transaction) error {
	if t.status == StatusAborted {
		if t.serialErr != nil {
			return t.serialErr
		}
		return fmt.Errorf("ssilock: transaction %d already aborted", t.ID)
	}
	if t.status == StatusCommitted {
		return fmt.Errorf("ssilock: transaction %d already committed", t.ID)
	}
	return nil
}

func (e *Engine) countTupleLocksOnPageLocked(t *Transaction, pk PageKey) int {
	n := 0
	for tk := range t.tupleLocks {
		if tk.Rel == pk.Rel && tk.Page == pk.Page {
			n++
		}
	}
	return n
}

func (e *Engine) countPageLocksOnRelLocked(t *Transaction, rel RelationID) int {
	n := 0
	for pk := range t.pageLocks {
		if pk.Rel == rel {
			n++
		}
	}
	return n
}

// escalateTupleToPageLocked atomically folds all of t's tuple locks on pk
// into one page lock and releases the tuple locks. The folded page lock may
// itself immediately escalate to a relation lock.
func (e *Engine) escalateTupleToPageLocked(t *Transaction, pk PageKey) {
	e.tupleEscalations++
	for tk := range t.tupleLocks {
		if tk.Rel == pk.Rel && tk.Page == pk.Page {
			removeHolder(e.tupleLocks, tk, t.ID)
			delete(t.tupleLocks, tk)
		}
	}
	e.addPageLockLocked(t, pk)
}

// escalatePageToRelationLocked atomically folds all of t's page locks on rel
// into one relation lock, releasing the page locks and any tuple locks that
// belong to those pages.
func (e *Engine) escalatePageToRelationLocked(t *Transaction, rel RelationID) {
	e.pageEscalations++
	for pk := range t.pageLocks {
		if pk.Rel != rel {
			continue
		}
		removeHolder(e.pageLocks, pk, t.ID)
		delete(t.pageLocks, pk)
	}
	for tk := range t.tupleLocks {
		if tk.Rel == rel {
			removeHolder(e.tupleLocks, tk, t.ID)
			delete(t.tupleLocks, tk)
		}
	}
	e.addRelationLockLocked(t, rel)
}

func (e *Engine) addPageLockLocked(t *Transaction, pk PageKey) {
	if _, ok := t.relLocks[pk.Rel]; ok {
		return // covered by the coarser relation lock
	}
	// A page lock covers every tuple lock of this txn on the page.
	for tk := range t.tupleLocks {
		if tk.Rel == pk.Rel && tk.Page == pk.Page {
			removeHolder(e.tupleLocks, tk, t.ID)
			delete(t.tupleLocks, tk)
		}
	}
	if _, ok := t.pageLocks[pk]; !ok {
		t.pageLocks[pk] = struct{}{}
		addHolder(e.pageLocks, pk, t.ID)
	}
	if e.countPageLocksOnRelLocked(t, pk.Rel) > e.cfg.MaxPageLocksPerRel {
		e.escalatePageToRelationLocked(t, pk.Rel)
	}
}

func (e *Engine) addRelationLockLocked(t *Transaction, rel RelationID) {
	if _, ok := t.relLocks[rel]; ok {
		return
	}
	// The relation lock covers every finer lock of this txn on the relation.
	for pk := range t.pageLocks {
		if pk.Rel == rel {
			removeHolder(e.pageLocks, pk, t.ID)
			delete(t.pageLocks, pk)
		}
	}
	for tk := range t.tupleLocks {
		if tk.Rel == rel {
			removeHolder(e.tupleLocks, tk, t.ID)
			delete(t.tupleLocks, tk)
		}
	}
	t.relLocks[rel] = struct{}{}
	addHolder(e.relLocks, rel, t.ID)
}

func addHolder[K comparable](table map[K]map[uint64]struct{}, key K, id uint64) {
	holders, ok := table[key]
	if !ok {
		holders = make(map[uint64]struct{})
		table[key] = holders
	}
	holders[id] = struct{}{}
}

func removeHolder[K comparable](table map[K]map[uint64]struct{}, key K, id uint64) {
	holders, ok := table[key]
	if !ok {
		return
	}
	delete(holders, id)
	if len(holders) == 0 {
		delete(table, key)
	}
}

// removeAllLocksLocked detaches every SIREAD lock held by t from both the
// global tables and the transaction's own sets. Used by abort and by the
// watermark-driven garbage collector.
func (e *Engine) removeAllLocksLocked(t *Transaction) {
	for tk := range t.tupleLocks {
		removeHolder(e.tupleLocks, tk, t.ID)
	}
	t.tupleLocks = map[TupleKey]struct{}{}
	for pk := range t.pageLocks {
		removeHolder(e.pageLocks, pk, t.ID)
	}
	t.pageLocks = map[PageKey]struct{}{}
	for rel := range t.relLocks {
		removeHolder(e.relLocks, rel, t.ID)
	}
	t.relLocks = map[RelationID]struct{}{}
}

func (e *Engine) checkInvariantsLocked() error {
	// Every holder reference in a global table must point at a known txn whose
	// own per-txn set contains the same key, and vice versa.
	for k, holders := range e.tupleLocks {
		if len(holders) == 0 {
			return fmt.Errorf("empty holder set for tuple lock %+v", k)
		}
		for id := range holders {
			t, ok := e.txns[id]
			if !ok {
				return fmt.Errorf("tuple lock %+v references missing txn %d", k, id)
			}
			if _, ok := t.tupleLocks[k]; !ok {
				return fmt.Errorf("txn %d missing tuple lock %+v", id, k)
			}
		}
	}
	for k, holders := range e.pageLocks {
		if len(holders) == 0 {
			return fmt.Errorf("empty holder set for page lock %+v", k)
		}
		for id := range holders {
			t, ok := e.txns[id]
			if !ok {
				return fmt.Errorf("page lock %+v references missing txn %d", k, id)
			}
			if _, ok := t.pageLocks[k]; !ok {
				return fmt.Errorf("txn %d missing page lock %+v", id, k)
			}
		}
	}
	for k, holders := range e.relLocks {
		if len(holders) == 0 {
			return fmt.Errorf("empty holder set for relation lock %d", k)
		}
		for id := range holders {
			t, ok := e.txns[id]
			if !ok {
				return fmt.Errorf("relation lock %d references missing txn %d", k, id)
			}
			if _, ok := t.relLocks[k]; !ok {
				return fmt.Errorf("txn %d missing relation lock %d", id, k)
			}
		}
	}
	for id, t := range e.txns {
		for k := range t.tupleLocks {
			holders, ok := e.tupleLocks[k]
			if !ok {
				return fmt.Errorf("txn %d tuple lock %+v absent from global table", id, k)
			}
			if _, ok := holders[id]; !ok {
				return fmt.Errorf("txn %d absent from tuple holders of %+v", id, k)
			}
		}
		for k := range t.pageLocks {
			holders, ok := e.pageLocks[k]
			if !ok {
				return fmt.Errorf("txn %d page lock %+v absent from global table", id, k)
			}
			if _, ok := holders[id]; !ok {
				return fmt.Errorf("txn %d absent from page holders of %+v", id, k)
			}
		}
		for k := range t.relLocks {
			holders, ok := e.relLocks[k]
			if !ok {
				return fmt.Errorf("txn %d relation lock %d absent from global table", id, k)
			}
			if _, ok := holders[id]; !ok {
				return fmt.Errorf("txn %d absent from relation holders of %d", id, k)
			}
		}
	}
	return nil
}
