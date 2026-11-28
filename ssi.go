package mvcc

// acquireSIREADLocked records a point or range predicate read. It then checks
// writes that already happened, which is the second half of rw construction:
// conflicts must be discovered whether the read or the write comes first.
func (db *DB) acquireSIREADLocked(tx *Txn, lock SIREADLock) error {
	if err := db.checkActiveLocked(tx); err != nil {
		return err
	}

	alreadyLocked := false
	for _, existing := range tx.locks {
		if existing == lock {
			alreadyLocked = true
			break
		}
	}
	if !alreadyLocked {
		tx.locks = append(tx.locks, lock)
	}

	for key, writerSet := range db.writers {
		if !lock.Matches(key) {
			continue
		}
		for writerID := range writerSet {
			if tx.state != StatusActive {
				return ErrSerializationFailure
			}
			writer := db.txns[writerID]
			if writer == nil || writer.ID == tx.ID {
				continue
			}
			if !db.concurrentLocked(tx, writer) {
				continue
			}
			if err := db.addRWLocked(tx, writer, tx); err != nil {
				return err
			}
			if tx.state != StatusActive {
				return ErrSerializationFailure
			}
		}
	}
	return nil
}

// addReaderConflictsLocked is called after a write is recorded. Every retained
// SIREAD lock matching the key belongs to a potential T1; the writer is T2.
func (db *DB) addReaderConflictsLocked(writer *Txn, key string) error {
	readers := db.txnsByIDLocked()

	for _, reader := range readers {
		if writer.state != StatusActive {
			return ErrSerializationFailure
		}
		if reader == nil || reader.ID == writer.ID || reader.state == StatusAborted {
			continue
		}
		matched := false
		for _, lock := range reader.locks {
			if lock.Matches(key) {
				matched = true
				break
			}
		}
		if !matched || !db.concurrentLocked(reader, writer) {
			continue
		}
		if err := db.addRWLocked(reader, writer, writer); err != nil {
			return err
		}
		if writer.state != StatusActive {
			return ErrSerializationFailure
		}
	}
	return nil
}

func (db *DB) addRWLocked(reader, writer, current *Txn) error {
	if reader.state == StatusAborted || writer.state == StatusAborted {
		return nil
	}
	if _, exists := reader.outConflicts[writer.ID]; exists {
		return nil
	}
	reader.outConflicts[writer.ID] = struct{}{}
	writer.inConflicts[reader.ID] = struct{}{}
	return db.resolveDangerousLocked(current)
}

// concurrentLocked reports whether two transactions overlap in snapshot order.
// A committed transaction whose commit was visible to the other transaction's
// snapshot is not concurrent and cannot create an rw edge.
func (db *DB) concurrentLocked(a, b *Txn) bool {
	if a == nil || b == nil || a.ID == b.ID {
		return false
	}
	if a.state == StatusAborted || b.state == StatusAborted {
		return false
	}
	if a.state == StatusCommitted && a.commitSeq <= b.Snapshot.MaxCommitSeq {
		return false
	}
	if b.state == StatusCommitted && b.commitSeq <= a.Snapshot.MaxCommitSeq {
		return false
	}
	return true
}

type dangerousStructure struct {
	a *Txn
	p *Txn
	b *Txn
}

// resolveDangerousLocked aborts victims until no currently realizable dangerous
// structure remains. current is the transaction performing the operation; a
// transaction whose Commit is in progress has a provisional commitSeq and
// committing=true, which lets it participate as T3 before it becomes visible.
func (db *DB) resolveDangerousLocked(current *Txn) error {
	limit := len(db.txns) + 2
	for i := 0; i < limit; i++ {
		structure := db.findDangerousLocked()
		if structure == nil {
			return nil
		}

		victim := db.chooseVictimLocked(*structure)
		if victim == nil {
			if current != nil && current.state == StatusActive {
				db.abortLocked(current, ErrSerializationFailure)
				return ErrSerializationFailure
			}
			return nil
		}
		db.abortLocked(victim, ErrSerializationFailure)
		if current != nil && victim.ID == current.ID {
			return ErrSerializationFailure
		}
	}
	if current != nil && current.state == StatusActive {
		db.abortLocked(current, ErrSerializationFailure)
		return ErrSerializationFailure
	}
	return nil
}

func (db *DB) chooseVictimLocked(s dangerousStructure) *Txn {
	// Preferred victim: the pivot (T2) if it is still active.
	if s.p != nil && s.p.state == StatusActive {
		return s.p
	}
	// If T2 already committed, abort an active T1.
	if s.a != nil && s.a.state == StatusActive {
		return s.a
	}
	// If T1 and T2 are committed, reject the committing T3.
	if s.b != nil && s.b.state == StatusActive && s.b.committing {
		return s.b
	}
	return nil
}

func (db *DB) findDangerousLocked() *dangerousStructure {
	for _, pivot := range db.txnsByIDLocked() {
		if pivot.state == StatusAborted || len(pivot.inConflicts) == 0 || len(pivot.outConflicts) == 0 {
			continue
		}
		incoming := sortedTxnIDs(pivot.inConflicts)
		outgoing := sortedTxnIDs(pivot.outConflicts)
		for _, aID := range incoming {
			a := db.txns[aID]
			if a == nil || a.state == StatusAborted || a.ID == pivot.ID {
				continue
			}
			for _, bID := range outgoing {
				b := db.txns[bID]
				if b == nil || b.state == StatusAborted || b.ID == pivot.ID {
					continue
				}
				if !db.isCommittedLikeLocked(b) {
					continue
				}
				if !db.isFirstCommitterLocked(a, pivot, b) {
					continue
				}
				return &dangerousStructure{a: a, p: pivot, b: b}
			}
		}
	}
	return nil
}

func (db *DB) isCommittedLikeLocked(tx *Txn) bool {
	return tx.state == StatusCommitted || (tx.state == StatusActive && tx.committing)
}

func (db *DB) isFirstCommitterLocked(a, p, b *Txn) bool {
	// T3 must commit before each of T1 and T2 that has already committed. If
	// they are the same transaction (a two-cycle of rw edges), equality is fine.
	if a.state == StatusCommitted && a.ID != b.ID && a.commitSeq < b.commitSeq {
		return false
	}
	if p.state == StatusCommitted && p.ID != b.ID && p.commitSeq < b.commitSeq {
		return false
	}
	return true
}
