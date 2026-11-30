package ssilock

import "fmt"

// WriteTuple models a write under SSI: it walks the full Tuple -> Page ->
// Relation ancestor chain of SIREAD holders and registers an rw-antidependency
// (reader -> writer) with every concurrent holder. The chain walk is what
// guarantees conflicts are never missed after lock escalation.
func (e *Engine) WriteTuple(t *Transaction, rel RelationID, page PageID, tuple TupleID) error {
	e.mu.Lock()
	defer e.mu.Unlock()
	if err := e.usableLocked(t); err != nil {
		return err
	}
	if t.readOnly {
		return ErrReadOnly
	}
	tk := TupleKey{Rel: rel, Page: page, Tuple: tuple}
	pk := PageKey{Rel: rel, Page: page}
	e.fireConflictLocked(t, e.collectTupleHoldersLocked(tk, pk, rel))
	return e.usableLocked(t)
}

// WritePage probes page and relation level holders of the written page.
func (e *Engine) WritePage(t *Transaction, rel RelationID, page PageID) error {
	e.mu.Lock()
	defer e.mu.Unlock()
	if err := e.usableLocked(t); err != nil {
		return err
	}
	if t.readOnly {
		return ErrReadOnly
	}
	pk := PageKey{Rel: rel, Page: page}
	e.fireConflictLocked(t, e.collectPageHoldersLocked(pk, rel))
	return e.usableLocked(t)
}

// WriteRelation probes relation level holders of the written relation.
func (e *Engine) WriteRelation(t *Transaction, rel RelationID) error {
	e.mu.Lock()
	defer e.mu.Unlock()
	if err := e.usableLocked(t); err != nil {
		return err
	}
	if t.readOnly {
		return ErrReadOnly
	}
	e.fireConflictLocked(t, e.collectRelationHoldersLocked(rel))
	return e.usableLocked(t)
}

// collectTupleHoldersLocked returns the de-duplicated set of concurrent
// transactions holding a SIREAD lock covering tk, at any of the three
// granularities.
func (e *Engine) collectTupleHoldersLocked(tk TupleKey, pk PageKey, rel RelationID) map[uint64]struct{} {
	out := make(map[uint64]struct{})
	for id := range e.tupleLocks[tk] {
		out[id] = struct{}{}
	}
	for id := range e.pageLocks[pk] {
		out[id] = struct{}{}
	}
	for id := range e.relLocks[rel] {
		out[id] = struct{}{}
	}
	return out
}

func (e *Engine) collectPageHoldersLocked(pk PageKey, rel RelationID) map[uint64]struct{} {
	out := make(map[uint64]struct{})
	for id := range e.pageLocks[pk] {
		out[id] = struct{}{}
	}
	for id := range e.relLocks[rel] {
		out[id] = struct{}{}
	}
	return out
}

func (e *Engine) collectRelationHoldersLocked(rel RelationID) map[uint64]struct{} {
	out := make(map[uint64]struct{})
	for id := range e.relLocks[rel] {
		out[id] = struct{}{}
	}
	return out
}

// fireConflictLocked adds an rw edge reader -> writer for every concurrent
// reader and then evaluates the newly closed dangerous structures.
func (e *Engine) fireConflictLocked(writer *Transaction, readers map[uint64]struct{}) {
	for id := range readers {
		if id == writer.ID {
			continue // a txn never conflicts with itself
		}
		reader, ok := e.txns[id]
		if !ok {
			continue
		}
		if !e.concurrentLocked(reader, writer) {
			continue
		}
		e.addEdgeLocked(reader, writer)
	}
}

// addEdgeLocked records an rw-antidependency edge in -> out and re-runs the
// danger predicate at both endpoints. Edges are only added once.
func (e *Engine) addEdgeLocked(in, out *Transaction) {
	if _, dup := in.outConflict[out.ID]; dup {
		return
	}
	in.outConflict[out.ID] = struct{}{}
	out.inConflict[in.ID] = struct{}{}
	// The new edge can turn either endpoint into the pivot T2 of a
	// T1 -rw-> T2 -rw-> T3 structure.
	e.checkDangerLocked(in)
	if out.status == StatusActive {
		e.checkDangerLocked(out)
	}
}

// checkDangerLocked implements the strict SSI danger predicate: pivot has at
// least one incoming edge (T1 -> pivot) and one outgoing edge
// (pivot -> T3), and the transactions at the three positions are mutually
// concurrent. When the structure is present an abort victim is arbitrated.
func (e *Engine) checkDangerLocked(pivot *Transaction) {
	if len(pivot.inConflict) == 0 || len(pivot.outConflict) == 0 {
		return
	}
	for t1ID := range pivot.inConflict {
		t1, ok := e.txns[t1ID]
		if !ok {
			continue
		}
		for t3ID := range pivot.outConflict {
			t3, ok := e.txns[t3ID]
			if !ok {
				continue
			}
			// The three transactions must overlap; SSI only aborts on
			// concurrent anti-dependency structures.
			if !e.concurrentLocked(t1, pivot) ||
				!e.concurrentLocked(pivot, t3) ||
				!e.concurrentLocked(t1, t3) {
				continue
			}
			e.arbitrateLocked(t1, pivot, t3)
			if pivot.status != StatusActive {
				return
			}
		}
	}
}

// arbitrateLocked chooses the abort victim for the confirmed dangerous
// structure. Preference order:
//  1. an active, non-safe read-write pivot (the classic cheapest victim);
//  2. an active read-write T3 (the "T3 committed first" rule: if T3 already
//     committed it cannot be undone, so the pivot is aborted instead);
//  3. the pivot if it is still active;
//  4. an active T1 as last resort.
//
// SAFE_SNAPSHOT read-only transactions are never eligible because they hold
// no locks and no edges can point at them.
func (e *Engine) arbitrateLocked(t1, pivot, t3 *Transaction) {
	victim := (*Transaction)(nil)
	switch {
	case pivot.status == StatusActive && !pivot.readOnly:
		victim = pivot
	case t3.status == StatusActive && !t3.readOnly:
		victim = t3
	case pivot.status == StatusActive:
		victim = pivot
	case t1.status == StatusActive:
		victim = t1
	default:
		return // all three finished; nothing to abort anymore
	}
	e.abortInternalLocked(victim)
}

// abortInternalLocked marks an active transaction as doomed by SSI and
// immediately removes all of its predicate locks and conflict edges so that
// other running transactions can neither leak memory nor be falsely accused.
func (e *Engine) abortInternalLocked(t *Transaction) {
	if t.status != StatusActive {
		return
	}
	t.status = StatusAborted
	e.nextSeq++
	t.endSeq = e.nextSeq
	t.serialErr = fmt.Errorf("%w: transaction %d selected as abort victim", ErrSerializationFailure, t.ID)
	e.abortedBySSI++
	e.removeAllLocksLocked(t)
	e.removeAllEdgesLocked(t)
	e.recomputeXminLocked()
	e.gcLocked()
	e.cv.Broadcast()
}

// removeAllEdgesLocked deletes every rw edge touching t from both endpoints'
// adjacency sets and drops t's own sets.
func (e *Engine) removeAllEdgesLocked(t *Transaction) {
	for peerID := range t.inConflict {
		if peer, ok := e.txns[peerID]; ok {
			delete(peer.outConflict, t.ID)
		}
	}
	for peerID := range t.outConflict {
		if peer, ok := e.txns[peerID]; ok {
			delete(peer.inConflict, t.ID)
		}
	}
	t.inConflict = map[uint64]struct{}{}
	t.outConflict = map[uint64]struct{}{}
}
