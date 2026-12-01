package txengine

import (
	"fmt"
	"sort"
	"time"
)

type writeVersion struct {
	version uint64
	record  WriteRecord
}

func (e *Engine) readLockLocked(key string) (Lock, bool, error) {
	value, ok, err := e.store.Get(CFLock, []byte(key))
	if err != nil || !ok {
		return Lock{}, ok, err
	}
	lock, err := DecodeLock(value)
	if err != nil {
		return Lock{}, false, err
	}
	return lock, true, nil
}

func (e *Engine) writeVersionsLocked(key string) ([]writeVersion, error) {
	start, end := versionRange(key)
	pairs, err := e.store.Scan(CFWrite, start, end)
	if err != nil {
		return nil, err
	}
	versions := make([]writeVersion, 0, len(pairs))
	for _, pair := range pairs {
		decodedKey, version, err := DecodeWriteKey(pair.Key)
		if err != nil || decodedKey != key {
			continue
		}
		record, err := DecodeWrite(pair.Value)
		if err != nil {
			return nil, err
		}
		if record.CommitTS == 0 {
			record.CommitTS = version
		}
		versions = append(versions, writeVersion{version: version, record: record})
	}
	sort.Slice(versions, func(i, j int) bool { return versions[i].version < versions[j].version })
	return versions, nil
}

func (e *Engine) findTxnCommitLocked(key string, startTS uint64) (WriteRecord, bool, error) {
	versions, err := e.writeVersionsLocked(key)
	if err != nil {
		return WriteRecord{}, false, err
	}
	var best WriteRecord
	found := false
	for _, version := range versions {
		record := version.record
		if record.StartTS != startTS || record.Kind == OpRollback {
			continue
		}
		record.CommitTS = version.version
		if !found || record.CommitTS > best.CommitTS {
			best = record
			found = true
		}
	}
	return best, found, nil
}

func (e *Engine) hasRollbackLocked(key string, startTS uint64) (bool, error) {
	value, ok, err := e.store.Get(CFWrite, WriteKey(key, startTS))
	if err != nil || !ok {
		return false, err
	}
	record, err := DecodeWrite(value)
	if err != nil {
		return false, err
	}
	return record.StartTS == startTS && record.Kind == OpRollback, nil
}

func (e *Engine) checkWriteConflictLocked(key string, startTS uint64) (WriteRecord, bool, error) {
	versions, err := e.writeVersionsLocked(key)
	if err != nil {
		return WriteRecord{}, false, err
	}
	for _, version := range versions {
		if version.version < startTS {
			continue
		}
		if version.record.Kind == OpRollback {
			continue
		}
		record := version.record
		record.CommitTS = version.version
		return record, true, nil
	}
	return WriteRecord{}, false, nil
}

// preflightLocked checks every key while Engine.mu is held.  Resolving a lock
// may create new committed writes, so conflict checks happen after resolution.
func (e *Engine) preflightLocked(keys []string, startTS uint64) error {
	for _, key := range keys {
		lock, ok, err := e.readLockLocked(key)
		if err != nil {
			return err
		}
		if ok && lock.StartTS != startTS {
			status, _, err := e.resolveLockLocked(key, &lock)
			if err != nil {
				return err
			}
			if status == TxnPending {
				return &LockedError{Key: key, Lock: lock}
			}
			lock, ok, err = e.readLockLocked(key)
			if err != nil {
				return err
			}
			if ok && lock.StartTS != startTS {
				return &LockedError{Key: key, Lock: lock}
			}
		}

		record, conflict, err := e.checkWriteConflictLocked(key, startTS)
		if err != nil {
			return err
		}
		if conflict {
			return &WriteConflictError{
				Key:             key,
				StartTS:         startTS,
				ConflictTS:      record.CommitTS,
				ConflictStartTS: record.StartTS,
			}
		}
	}
	return nil
}

func (e *Engine) getAt(key string, readTS, ownStartTS uint64) ([]byte, bool, error) {
	deadline := time.Now().Add(e.lockWait)
	for {
		e.mu.Lock()
		lock, ok, err := e.readLockLocked(key)
		if err != nil {
			e.mu.Unlock()
			return nil, false, err
		}
		if ok && lock.StartTS != ownStartTS {
			status, _, err := e.resolveLockLocked(key, &lock)
			if err != nil {
				e.mu.Unlock()
				return nil, false, err
			}
			if status == TxnPending {
				e.mu.Unlock()
				if e.lockWait <= 0 || !time.Now().Before(deadline) {
					return nil, false, &LockedError{Key: key, Lock: lock}
				}
				time.Sleep(2 * time.Millisecond)
				continue
			}
			e.mu.Unlock()
			continue
		}

		value, exists, err := e.readCommittedLocked(key, readTS)
		if err == nil && !exists {
			repaired, repairErr := e.repairOrphanDataLocked(key, readTS)
			if repairErr != nil {
				err = repairErr
			} else if repaired {
				value, exists, err = e.readCommittedLocked(key, readTS)
			}
		}
		e.mu.Unlock()
		return value, exists, err
	}
}

func (e *Engine) readCommittedLocked(key string, readTS uint64) ([]byte, bool, error) {
	versions, err := e.writeVersionsLocked(key)
	if err != nil {
		return nil, false, err
	}
	var chosen *WriteRecord
	for i := range versions {
		record := versions[i].record
		if versions[i].version > readTS || record.Kind == OpRollback {
			continue
		}
		if chosen == nil || versions[i].version > chosen.CommitTS {
			copyRecord := record
			copyRecord.CommitTS = versions[i].version
			chosen = &copyRecord
		}
	}
	if chosen == nil || chosen.Kind == OpDelete {
		return nil, false, nil
	}
	value, ok, err := e.store.Get(CFData, DataKey(key, chosen.StartTS))
	if err != nil {
		return nil, false, err
	}
	if !ok {
		return nil, false, fmt.Errorf("%w: key %q start_ts=%d", ErrDataMissing, key, chosen.StartTS)
	}
	return value, true, nil
}

func (e *Engine) dataVersionsLocked(key string) ([]writeVersion, error) {
	start, end := versionRange(key)
	pairs, err := e.store.Scan(CFData, start, end)
	if err != nil {
		return nil, err
	}
	versions := make([]writeVersion, 0, len(pairs))
	for _, pair := range pairs {
		decodedKey, version, err := DecodeDataKey(pair.Key)
		if err != nil || decodedKey != key {
			continue
		}
		versions = append(versions, writeVersion{
			version: version,
			record:  WriteRecord{StartTS: version, CommitTS: version, Kind: OpPut},
		})
	}
	sort.Slice(versions, func(i, j int) bool { return versions[i].version < versions[j].version })
	return versions, nil
}

// repairOrphanDataLocked handles the "secondary lock was lost" fault.  A Data
// version without a visible Write record is normally invisible.  If another
// key of the same transaction has a commit record, or a surviving lock names
// the transaction, the reader can prove the outcome and restore this key's
// Write record.
func (e *Engine) repairOrphanDataLocked(key string, readTS uint64) (bool, error) {
	versions, err := e.dataVersionsLocked(key)
	if err != nil {
		return false, err
	}
	for _, version := range versions {
		if version.version > readTS {
			continue
		}
		record, committed, err := e.findAnyCommitByStartLocked(version.version)
		if err != nil {
			return false, err
		}
		if committed {
			if err := e.commitOneKeyLocked(key, version.version, record.CommitTS); err != nil {
				return false, err
			}
			return true, nil
		}

		lockKey, lock, found, err := e.findAnyLockByStartLocked(version.version)
		if err != nil {
			return false, err
		}
		if found {
			status, _, err := e.resolveLockLocked(lockKey, &lock)
			if err != nil {
				return false, err
			}
			if status == TxnPending {
				return false, &LockedError{Key: lockKey, Lock: lock}
			}
			return status == TxnCommitted || status == TxnRolledBack, nil
		}
	}
	return false, nil
}

func (e *Engine) findAnyCommitByStartLocked(startTS uint64) (WriteRecord, bool, error) {
	pairs, err := e.store.Scan(CFWrite, nil, nil)
	if err != nil {
		return WriteRecord{}, false, err
	}
	var best WriteRecord
	found := false
	for _, pair := range pairs {
		_, version, err := DecodeWriteKey(pair.Key)
		if err != nil {
			continue
		}
		record, err := DecodeWrite(pair.Value)
		if err != nil {
			return WriteRecord{}, false, err
		}
		if record.StartTS != startTS || record.Kind == OpRollback {
			continue
		}
		record.CommitTS = version
		if !found || record.CommitTS < best.CommitTS {
			best = record
			found = true
		}
	}
	return best, found, nil
}

func (e *Engine) findAnyLockByStartLocked(startTS uint64) (string, Lock, bool, error) {
	pairs, err := e.store.Scan(CFLock, nil, nil)
	if err != nil {
		return "", Lock{}, false, err
	}
	for _, pair := range pairs {
		lock, err := DecodeLock(pair.Value)
		if err != nil {
			return "", Lock{}, false, err
		}
		if lock.StartTS == startTS {
			return string(pair.Key), lock, true, nil
		}
	}
	return "", Lock{}, false, nil
}

func (e *Engine) resolveKeyLocked(key string) (TxnStatus, uint64, error) {
	lock, ok, err := e.readLockLocked(key)
	if err != nil {
		return TxnNotFound, 0, err
	}
	if !ok {
		return TxnNotFound, 0, nil
	}
	return e.resolveLockLocked(key, &lock)
}

// resolveLockLocked is the complete lock resolver.  It first checks the
// primary's commit/rollback records.  For a live asynchronously committed
// transaction it inspects every declared lock and uses the maximum
// min_commit_ts as the final commit timestamp.
func (e *Engine) resolveLockLocked(key string, lock *Lock) (TxnStatus, uint64, error) {
	if err := e.fault(FaultBeforeResolve, key); err != nil {
		return TxnPending, 0, err
	}
	if lock.StartTS == 0 || lock.Primary == "" {
		if err := e.store.Delete(CFLock, []byte(key)); err != nil {
			return TxnPending, 0, err
		}
		return TxnRolledBack, 0, nil
	}

	// The normal Percolator decision is recorded on the primary key.
	if record, ok, err := e.findTxnCommitLocked(lock.Primary, lock.StartTS); err != nil {
		return TxnPending, 0, err
	} else if ok {
		if err := e.applyCommitFromLockLocked(*lock, record.CommitTS); err != nil {
			return TxnPending, 0, err
		}
		return TxnCommitted, record.CommitTS, nil
	}
	if ok, err := e.hasRollbackLocked(lock.Primary, lock.StartTS); err != nil {
		return TxnPending, 0, err
	} else if ok {
		if err := e.rollbackFromLockLocked(*lock, key); err != nil {
			return TxnPending, 0, err
		}
		return TxnRolledBack, 0, nil
	}

	primaryLock, primaryLocked, err := e.readLockLocked(lock.Primary)
	if err != nil {
		return TxnPending, 0, err
	}
	if primaryLocked && primaryLock.StartTS == lock.StartTS {
		if primaryLock.AsyncCommit {
			complete, maxMin, committedTS, err := e.asyncCompleteLocked(primaryLock)
			if err != nil {
				return TxnPending, 0, err
			}
			if complete {
				commitTS := MaxUint64(maxMin, committedTS)
				commitTS = MaxUint64(commitTS, lock.StartTS+1)
				e.tso.Observe(commitTS)
				if err := e.finishAsyncLocked(primaryLock, commitTS); err != nil {
					return TxnPending, 0, err
				}
				return TxnCommitted, commitTS, nil
			}
			if !primaryLock.Expired(e.now()) {
				return TxnPending, 0, nil
			}
			if err := e.rollbackFromLockLocked(primaryLock, key); err != nil {
				return TxnPending, 0, err
			}
			return TxnRolledBack, 0, nil
		}

		// A synchronous transaction has not written its primary commit record
		// yet.  It may still be alive, so wait until its TTL expires.
		if !primaryLock.Expired(e.now()) {
			return TxnPending, 0, nil
		}
		if err := e.rollbackFromLockLocked(primaryLock, key); err != nil {
			return TxnPending, 0, err
		}
		return TxnRolledBack, 0, nil
	}

	// The primary lock is gone (or was replaced) and the primary has no commit or
	// rollback record.  For async commit, the complete secondary set is itself
	// sufficient evidence that prewrite finished; recover the transaction from
	// its secondaries and use max(min_commit_ts) as the final commit timestamp.
	if lock.AsyncCommit {
		complete, maxMin, committedTS, err := e.asyncCompleteFromSeedLocked(*lock, key)
		if err != nil {
			return TxnPending, 0, err
		}
		if complete {
			commitTS := MaxUint64(maxMin, committedTS)
			commitTS = MaxUint64(commitTS, lock.StartTS+1)
			e.tso.Observe(commitTS)
			if err := e.finishAsyncFromSeedLocked(*lock, key, commitTS); err != nil {
				return TxnPending, 0, err
			}
			return TxnCommitted, commitTS, nil
		}
	}

	// This is a partially cleaned-up transaction.  Wait for the TTL before
	// declaring it rolled back; a live primary lock owned by another
	// transaction likewise means the old transaction cannot be completed by
	// this resolver.
	if !lock.Expired(e.now()) {
		return TxnPending, 0, nil
	}
	if err := e.rollbackFromLockLocked(*lock, key); err != nil {
		return TxnPending, 0, err
	}
	return TxnRolledBack, 0, nil
}

// asyncCompleteLocked verifies that every key of an async transaction has
// either its lock or an already committed version.  A missing lock, rollback
// marker, or foreign lock means prewrite completion cannot be proven.
func (e *Engine) asyncCompleteLocked(primary Lock) (bool, uint64, uint64, error) {
	keys := lockKeys(primary, "")
	maxMin := primary.MinCommitTS
	var committedTS uint64
	for _, key := range keys {
		lock, ok, err := e.readLockLocked(key)
		if err != nil {
			return false, 0, 0, err
		}
		if ok && lock.StartTS == primary.StartTS {
			maxMin = MaxUint64(maxMin, lock.MinCommitTS)
			continue
		}
		if ok {
			return false, 0, 0, nil
		}
		record, committed, err := e.findTxnCommitLocked(key, primary.StartTS)
		if err != nil {
			return false, 0, 0, err
		}
		if committed {
			maxMin = MaxUint64(maxMin, record.CommitTS)
			committedTS = MaxUint64(committedTS, record.CommitTS)
			continue
		}
		rolledBack, err := e.hasRollbackLocked(key, primary.StartTS)
		if err != nil {
			return false, 0, 0, err
		}
		if rolledBack {
			return false, 0, 0, nil
		}
		return false, 0, 0, nil
	}
	return true, maxMin, committedTS, nil
}

// asyncCompleteFromSeedLocked is the "primary lost" recovery path.  It accepts
// a missing primary lock only when the seed lock names its complete secondary
// set; every declared secondary must be present or already committed, and no
// rollback marker may exist.
func (e *Engine) asyncCompleteFromSeedLocked(seed Lock, currentKey string) (bool, uint64, uint64, error) {
	if len(seed.Keys) == 0 && len(seed.Secondaries) == 0 {
		return false, 0, 0, nil
	}
	keys := lockKeys(seed, currentKey)
	maxMin := seed.MinCommitTS
	var committedTS uint64
	for _, key := range keys {
		lock, ok, err := e.readLockLocked(key)
		if err != nil {
			return false, 0, 0, err
		}
		if ok && lock.StartTS == seed.StartTS {
			maxMin = MaxUint64(maxMin, lock.MinCommitTS)
			continue
		}
		record, committed, err := e.findTxnCommitLocked(key, seed.StartTS)
		if err != nil {
			return false, 0, 0, err
		}
		if committed {
			maxMin = MaxUint64(maxMin, record.CommitTS)
			committedTS = MaxUint64(committedTS, record.CommitTS)
			continue
		}
		rolledBack, err := e.hasRollbackLocked(key, seed.StartTS)
		if err != nil {
			return false, 0, 0, err
		}
		if rolledBack {
			return false, 0, 0, nil
		}
		if key == seed.Primary {
			// The missing primary is exactly what this recovery path handles.
			continue
		}
		return false, 0, 0, nil
	}
	return true, maxMin, committedTS, nil
}

func (e *Engine) finishAsyncLocked(primary Lock, commitTS uint64) error {
	keys := lockKeys(primary, "")
	if _, ok, err := e.findTxnCommitLocked(primary.Primary, primary.StartTS); err != nil {
		return err
	} else if !ok {
		if err := e.putCommitRecordLocked(primary.Primary, primary.StartTS, commitTS, primary.Kind); err != nil {
			return err
		}
		if err := e.deleteOwnLockLocked(primary.Primary, primary.StartTS); err != nil {
			return err
		}
	}
	return e.commitKeysLocked(primary.Primary, keys, primary.StartTS, commitTS)
}

func (e *Engine) finishAsyncFromSeedLocked(seed Lock, currentKey string, commitTS uint64) error {
	keys := lockKeys(seed, currentKey)
	if _, ok, err := e.findTxnCommitLocked(seed.Primary, seed.StartTS); err != nil {
		return err
	} else if !ok {
		kind := OpDelete
		if lock, locked, err := e.readLockLocked(seed.Primary); err != nil {
			return err
		} else if locked && lock.StartTS == seed.StartTS {
			kind = lock.Kind
		} else if _, exists, err := e.store.Get(CFData, DataKey(seed.Primary, seed.StartTS)); err != nil {
			return err
		} else if exists {
			kind = OpPut
		}
		if err := e.putCommitRecordLocked(seed.Primary, seed.StartTS, commitTS, kind); err != nil {
			return err
		}
		if err := e.deleteOwnLockLocked(seed.Primary, seed.StartTS); err != nil {
			return err
		}
	}
	return e.commitKeysLocked(seed.Primary, keys, seed.StartTS, commitTS)
}

func (e *Engine) applyCommitFromLockLocked(lock Lock, commitTS uint64) error {
	keys := lockKeys(lock, "")
	return e.commitKeysLocked(lock.Primary, keys, lock.StartTS, commitTS)
}

func (e *Engine) commitKeysLocked(primary string, keys []string, startTS, commitTS uint64) error {
	seen := make(map[string]struct{}, len(keys)+1)
	if primary != "" {
		seen[primary] = struct{}{}
	}
	for _, key := range keys {
		seen[key] = struct{}{}
	}
	ordered := make([]string, 0, len(seen))
	for key := range seen {
		ordered = append(ordered, key)
	}
	sort.Strings(ordered)
	for _, key := range ordered {
		if err := e.commitOneKeyLocked(key, startTS, commitTS); err != nil {
			return err
		}
	}
	return nil
}

func (e *Engine) commitOneKeyLocked(key string, startTS, commitTS uint64) error {
	lock, locked, err := e.readLockLocked(key)
	if err != nil {
		return err
	}
	kind := OpDelete
	if locked && lock.StartTS == startTS {
		kind = lock.Kind
	} else if _, ok, err := e.store.Get(CFData, DataKey(key, startTS)); err != nil {
		return err
	} else if ok {
		kind = OpPut
	}
	if rec, ok, err := readRecordAt(e, key, commitTS); err != nil {
		return err
	} else if ok && rec.StartTS != startTS {
		return &WriteConflictError{Key: key, StartTS: startTS, ConflictTS: commitTS, ConflictStartTS: rec.StartTS}
	}
	if err := e.putCommitRecordLocked(key, startTS, commitTS, kind); err != nil {
		return err
	}
	if locked && lock.StartTS == startTS {
		if err := e.deleteOwnLockLocked(key, startTS); err != nil {
			return err
		}
	}
	return nil
}

func (e *Engine) putCommitRecordLocked(key string, startTS, commitTS uint64, kind OpKind) error {
	if kind == "" || kind == OpRollback {
		kind = OpDelete
	}
	if existing, ok, err := readRecordAt(e, key, commitTS); err != nil {
		return err
	} else if ok {
		if existing.StartTS == startTS && existing.Kind == kind {
			return nil
		}
		return fmt.Errorf("txengine: commit timestamp collision for key %q at %d", key, commitTS)
	}
	record := WriteRecord{StartTS: startTS, CommitTS: commitTS, Kind: kind}
	return e.store.Put(CFWrite, WriteKey(key, commitTS), EncodeWrite(record))
}

func readRecordAt(e *Engine, key string, version uint64) (WriteRecord, bool, error) {
	value, ok, err := e.store.Get(CFWrite, WriteKey(key, version))
	if err != nil || !ok {
		return WriteRecord{}, ok, err
	}
	record, err := DecodeWrite(value)
	if err != nil {
		return WriteRecord{}, false, err
	}
	if record.CommitTS == 0 {
		record.CommitTS = version
	}
	return record, true, nil
}

func (e *Engine) deleteOwnLockLocked(key string, startTS uint64) error {
	lock, ok, err := e.readLockLocked(key)
	if err != nil || !ok || lock.StartTS != startTS {
		return err
	}
	if err := e.fault(FaultBeforeLockDelete, key); err != nil {
		return err
	}
	return e.store.Delete(CFLock, []byte(key))
}

func (e *Engine) rollbackFromLockLocked(lock Lock, currentKey string) error {
	return e.rollbackKeysAtLocked(lockKeys(lock, currentKey), lock.StartTS)
}

func (e *Engine) rollbackKeysAtLocked(keys []string, startTS uint64) error {
	seen := make(map[string]struct{}, len(keys))
	ordered := make([]string, 0, len(keys))
	for _, key := range keys {
		if key == "" {
			continue
		}
		if _, ok := seen[key]; ok {
			continue
		}
		seen[key] = struct{}{}
		ordered = append(ordered, key)
	}
	sort.Strings(ordered)

	for _, key := range ordered {
		if err := e.rollbackKeyAtLocked(key, startTS); err != nil {
			return err
		}
	}
	return nil
}

// rollbackKeyAtLocked records a rollback for one key.  A rollback record at
// start_ts is the tombstone that makes a delayed client commit fail.
func (e *Engine) rollbackKeyAtLocked(key string, startTS uint64) error {
	if _, committed, err := e.findTxnCommitLocked(key, startTS); err != nil {
		return err
	} else if committed {
		return nil
	}
	lock, locked, err := e.readLockLocked(key)
	if err != nil {
		return err
	}
	mutations := []Mutation{
		PutMutation(CFWrite, WriteKey(key, startTS), EncodeWrite(WriteRecord{
			StartTS: startTS, CommitTS: startTS, Kind: OpRollback,
		})),
		DeleteMutation(CFData, DataKey(key, startTS)),
	}
	if locked && lock.StartTS == startTS {
		if err := e.fault(FaultBeforeLockDelete, key); err != nil {
			return err
		}
		mutations = append(mutations, DeleteMutation(CFLock, []byte(key)))
	}
	return e.store.Batch(mutations)
}

func lockKeys(lock Lock, extra string) []string {
	seen := make(map[string]struct{}, len(lock.Keys)+len(lock.Secondaries)+2)
	if lock.Primary != "" {
		seen[lock.Primary] = struct{}{}
	}
	for _, key := range lock.Secondaries {
		if key != "" {
			seen[key] = struct{}{}
		}
	}
	for _, key := range lock.Keys {
		if key != "" {
			seen[key] = struct{}{}
		}
	}
	if extra != "" {
		seen[extra] = struct{}{}
	}
	keys := make([]string, 0, len(seen))
	for key := range seen {
		keys = append(keys, key)
	}
	sort.Strings(keys)
	return keys
}
