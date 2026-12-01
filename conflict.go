package ssi

import (
	"fmt"
	"sort"
)

// ConflictEdge is a snapshot of one rw-antidependency edge. The direction is
// reader --rw--> writer: the reader's SIREAD predicate saw the old state and
// the writer later modified a matching key/range.
type ConflictEdge struct {
	Reader uint64
	Writer uint64
}

// DangerousStructure describes T1 --rw--> T2 --rw--> T3. The structure is
// unsafe when T3 has already committed while T1 has not committed before T3;
// a two-node cycle is also treated as dangerous.
type DangerousStructure struct {
	T1     uint64
	T2     uint64
	T3     uint64
	Reason string
}

type resolution struct {
	victim    uint64
	structure DangerousStructure
}

func (e *Engine) commitSSIConflictLocked(tx *Tx) *ConflictError {
	for _, structure := range e.dangerousStructuresLocked() {
		if structure.T1 == tx.id || structure.T2 == tx.id {
			return newSerializationConflict(
				tx.id,
				[]uint64{structure.T1, structure.T2, structure.T3},
				structure.Reason,
			)
		}
	}
	return nil
}

func (e *Engine) addRWEdgeLocked(readerID, writerID uint64) {
	if readerID == writerID {
		return
	}
	if e.edges[readerID] == nil {
		e.edges[readerID] = make(map[uint64]*rwEdge)
	}
	if _, exists := e.edges[readerID][writerID]; exists {
		return
	}
	e.edges[readerID][writerID] = &rwEdge{reader: readerID, writer: writerID}
	e.recomputeConflictFlagsLocked()
}

func (e *Engine) recomputeConflictFlagsLocked() {
	for _, tx := range e.transactions {
		tx.inConflict = false
		tx.outConflict = false
	}
	for readerID, outgoing := range e.edges {
		if reader := e.transactions[readerID]; reader != nil {
			reader.outConflict = true
		}
		for writerID := range outgoing {
			if writer := e.transactions[writerID]; writer != nil {
				writer.inConflict = true
			}
		}
	}
}

// detectWriteConflictsLocked checks a write against every retained SIREAD
// predicate. This is the path that turns a later range insert/update/delete
// into a phantom rw-antidependency.
func (e *Engine) detectWriteConflictsLocked(writer *Tx, key []byte) {
	for readerID, locks := range e.predicates {
		if readerID == writer.id {
			continue
		}
		reader := e.transactions[readerID]
		if !e.predicateOwnerOverlapsWriterLocked(reader, writer) {
			continue
		}
		for _, lock := range locks {
			if lock.matches(key) {
				e.addRWEdgeLocked(readerID, writer.id)
				break
			}
		}
	}
}

func (e *Engine) predicateOwnerOverlapsWriterLocked(reader *Tx, writer *Tx) bool {
	if reader == nil {
		return false
	}
	if reader.state == StatusActive {
		return true
	}
	if reader.state != StatusCommitted {
		return false
	}
	// The writer's snapshot was taken before the committed reader finished, so
	// the two transactions overlapped even if the reader committed first.
	return writer.snapshot < reader.commitSeq
}

// detectReadConflictsLocked checks an acquired predicate against writes that
// already happened before the read call: pending write intents and committed
// versions newer than the reader's snapshot.
func (e *Engine) detectReadConflictsLocked(reader *Tx, lock *predicate) {
	if lock.point {
		e.detectReadKeyConflictLocked(reader, lock.key)
		return
	}

	start := 0
	if lock.low != nil {
		start = sort.SearchStrings(e.keyOrder, string(lock.low))
	}
	end := len(e.keyOrder)
	if lock.high != nil {
		end = sort.SearchStrings(e.keyOrder, string(lock.high))
	}

	for index := start; index < end; index++ {
		key := e.keyOrder[index]
		if lock.matches([]byte(key)) {
			e.detectReadKeyConflictLocked(reader, []byte(key))
		}
	}
}

func (e *Engine) detectReadKeyConflictLocked(reader *Tx, key []byte) {
	keyText := string(key)

	for writerID := range e.pendingWrites[keyText] {
		if writerID != reader.id {
			e.addRWEdgeLocked(reader.id, writerID)
		}
	}

	chain := e.versions[keyText]
	visibleIndex := -1
	for index, version := range chain {
		if version.commitSeq <= reader.snapshot {
			visibleIndex = index
			break
		}
	}

	switch {
	case visibleIndex > 0:
		// chain[visibleIndex-1] is the first newer version that overwrote the
		// version visible to this snapshot.
		e.addRWEdgeLocked(reader.id, chain[visibleIndex-1].txID)
	case visibleIndex == -1 && len(chain) > 0:
		// The key was absent in the reader snapshot; the oldest version in
		// the descending chain is the first concurrent insert.
		e.addRWEdgeLocked(reader.id, chain[len(chain)-1].txID)
	}
}

// DangerousStructures returns all currently detectable unsafe chains.
func (e *Engine) DangerousStructures() []DangerousStructure {
	e.mu.Lock()
	defer e.mu.Unlock()
	return e.dangerousStructuresLocked()
}

func (e *Engine) dangerousStructuresLocked() []DangerousStructure {
	structures := make([]DangerousStructure, 0)
	seen := make(map[[3]uint64]bool)

	for t1, outgoing1 := range e.edges {
		for t2 := range outgoing1 {
			if t2 == t1 {
				continue
			}
			for t3 := range e.edges[t2] {
				if t3 == t2 {
					continue
				}
				if !e.dangerousOrderLocked(t1, t2, t3) {
					continue
				}
				triple := [3]uint64{t1, t2, t3}
				if seen[triple] {
					continue
				}
				seen[triple] = true
				structures = append(structures, DangerousStructure{
					T1:     t1,
					T2:     t2,
					T3:     t3,
					Reason: e.dangerousReasonLocked(t1, t2, t3),
				})
			}
		}
	}

	sort.Slice(structures, func(i, j int) bool {
		if structures[i].T1 != structures[j].T1 {
			return structures[i].T1 < structures[j].T1
		}
		if structures[i].T2 != structures[j].T2 {
			return structures[i].T2 < structures[j].T2
		}
		return structures[i].T3 < structures[j].T3
	})
	return structures
}

func (e *Engine) dangerousOrderLocked(t1, t2, t3 uint64) bool {
	// A -> B -> A is the two-transaction write-skew cycle.
	if t1 == t3 {
		return true
	}

	t3Tx := e.transactions[t3]
	t1Tx := e.transactions[t1]
	if t3Tx == nil || t3Tx.state != StatusCommitted {
		return false
	}
	if t1Tx == nil || t1Tx.state == StatusAborted || t1Tx.state == StatusRolledBack {
		return false
	}
	if t1Tx.state == StatusCommitted {
		return t3Tx.commitSeq < t1Tx.commitSeq
	}
	// T1 is still active while T3 has already committed, so T3 commits first.
	return true
}

func (e *Engine) dangerousReasonLocked(t1, t2, t3 uint64) string {
	if t1 == t3 {
		return fmt.Sprintf("rw-antidependency cycle T%d -> T%d -> T%d (write skew)", t1, t2, t3)
	}
	t3Tx := e.transactions[t3]
	t1Tx := e.transactions[t1]
	if t1Tx != nil && t1Tx.state == StatusCommitted && t3Tx != nil {
		return fmt.Sprintf(
			"dangerous rw chain T%d -> T%d -> T%d; T%d committed at sequence %d before T%d at sequence %d",
			t1, t2, t3, t3, t3Tx.commitSeq, t1, t1Tx.commitSeq,
		)
	}
	if t3Tx != nil {
		return fmt.Sprintf(
			"dangerous rw chain T%d -> T%d -> T%d; T%d committed at sequence %d before active T%d",
			t1, t2, t3, t3, t3Tx.commitSeq, t1,
		)
	}
	return "dangerous rw-antidependency chain"
}

// resolveDangerousStructuresLocked breaks unsafe chains. The source T1 is
// aborted when it is still active; otherwise the pivot T2 is aborted. This
// always removes at least one transaction from the dangerous structure.
func (e *Engine) resolveDangerousStructuresLocked() []resolution {
	structures := e.dangerousStructuresLocked()
	resolutions := make([]resolution, 0, len(structures))

	for _, structure := range structures {
		victim := uint64(0)
		if tx := e.transactions[structure.T1]; tx != nil && tx.state == StatusActive {
			victim = structure.T1
		} else if tx := e.transactions[structure.T2]; tx != nil && tx.state == StatusActive {
			victim = structure.T2
		} else if structure.T1 == structure.T3 {
			if tx := e.transactions[structure.T3]; tx != nil && tx.state == StatusActive {
				victim = structure.T3
			}
		}
		if victim == 0 {
			continue
		}
		if e.abortTransactionLocked(victim, structure.Reason) {
			resolutions = append(resolutions, resolution{victim: victim, structure: structure})
		}
	}
	return resolutions
}

func (e *Engine) abortTransactionLocked(id uint64, reason string) bool {
	tx := e.transactions[id]
	if tx == nil || tx.state != StatusActive {
		return false
	}
	tx.state = StatusAborted
	tx.abortReason = reason
	delete(e.active, id)
	e.cleanupTransactionGraphLocked(id)
	return true
}

func (e *Engine) cleanupTransactionGraphLocked(id uint64) {
	delete(e.predicates, id)

	for key, writers := range e.pendingWrites {
		delete(writers, id)
		if len(writers) == 0 {
			delete(e.pendingWrites, key)
		}
	}

	delete(e.edges, id)
	for _, outgoing := range e.edges {
		delete(outgoing, id)
	}
	e.recomputeConflictFlagsLocked()
}

// ConflictEdges returns all rw edges incident to this transaction.
func (t *Tx) ConflictEdges() []ConflictEdge {
	t.engine.mu.Lock()
	defer t.engine.mu.Unlock()

	edges := make([]ConflictEdge, 0)
	for writer := range t.engine.edges[t.id] {
		edges = append(edges, ConflictEdge{Reader: t.id, Writer: writer})
	}
	for reader, outgoing := range t.engine.edges {
		if _, exists := outgoing[t.id]; exists {
			edges = append(edges, ConflictEdge{Reader: reader, Writer: t.id})
		}
	}
	sort.Slice(edges, func(i, j int) bool {
		if edges[i].Reader != edges[j].Reader {
			return edges[i].Reader < edges[j].Reader
		}
		return edges[i].Writer < edges[j].Writer
	})
	return edges
}

// AllConflictEdges returns every current rw-antidependency edge.
func (e *Engine) AllConflictEdges() []ConflictEdge {
	e.mu.Lock()
	defer e.mu.Unlock()

	edges := make([]ConflictEdge, 0)
	for reader, outgoing := range e.edges {
		for writer := range outgoing {
			edges = append(edges, ConflictEdge{Reader: reader, Writer: writer})
		}
	}
	sort.Slice(edges, func(i, j int) bool {
		if edges[i].Reader != edges[j].Reader {
			return edges[i].Reader < edges[j].Reader
		}
		return edges[i].Writer < edges[j].Writer
	})
	return edges
}
