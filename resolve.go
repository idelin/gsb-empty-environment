package percolator

import (
	"fmt"
	"sort"
	"time"
)

type lockRef struct {
	shard *Shard
	lock  Lock
}

// ResolveLock deterministically resolves every residual lock belonging to
// startTS. Concurrent callers for the same start_ts are serialized, and shard
// locks provide an atomic visibility cut for the final decision.
func (s *Store) ResolveLock(startTS uint64) (ResolveResult, error) {
	if startTS == 0 {
		return ResolveResult{Outcome: ResolvePending}, fmt.Errorf("%w: zero start_ts", ErrInvalidTimestamp)
	}
	txnLock := s.resolutionMutex(startTS)
	txnLock.Lock()
	defer txnLock.Unlock()

	now := s.nowTime()
	shards := s.Shards()
	unlock := s.lockShards(shards)
	defer unlock()
	return s.resolveLocked(startTS, shards, now)
}

// ResolveLockFor is a convenience alias used by a reader that discovered a
// lock on key. The primary key is carried in the per-key lock metadata.
func (s *Store) ResolveLockFor(_ Key, startTS uint64) (ResolveResult, error) {
	return s.ResolveLock(startTS)
}

func (s *Store) resolveLocked(startTS uint64, shards []*Shard, now time.Time) (ResolveResult, error) {
	refs := make(map[Key]lockRef)
	primaryKey := Key("")
	for _, shard := range shards {
		for key, lock := range shard.locks {
			if lock.StartTS != startTS {
				continue
			}
			copied := cloneLock(*lock)
			refs[key] = lockRef{shard: shard, lock: copied}
			if copied.Primary == "" {
				copied.Primary = key
			}
			if copied.Primary == key {
				if primaryKey != "" && primaryKey != key {
					return ResolveResult{Outcome: ResolvePending}, fmt.Errorf(
						"%w: transaction %d has multiple primary locks",
						ErrLockConflict, startTS,
					)
				}
				primaryKey = key
			} else if primaryKey == "" {
				primaryKey = copied.Primary
			}
		}
	}
	if len(refs) == 0 {
		return ResolveResult{
			Outcome: ResolveNoop,
			Reason:  ResolveReasonAlreadyResolved,
		}, nil
	}
	if primaryKey == "" {
		return ResolveResult{Outcome: ResolvePending}, fmt.Errorf(
			"%w: transaction %d has no primary metadata", ErrLockConflict, startTS,
		)
	}

	for key, ref := range refs {
		if ref.lock.Primary != primaryKey {
			return ResolveResult{Outcome: ResolvePending}, fmt.Errorf(
				"%w: key %q points at primary %q, expected %q",
				ErrLockConflict, key, ref.lock.Primary, primaryKey,
			)
		}
	}

	primaryShard := s.ShardForKey(primaryKey)
	if primaryShard == nil {
		return ResolveResult{Outcome: ResolvePending}, fmt.Errorf(
			"%w: no shard for primary %q", ErrInvalidTxn, primaryKey,
		)
	}
	primaryRec, primaryCommitted := primaryShard.committedWriteLocked(primaryKey, startTS)
	primaryRolledBack := primaryShard.hasRollbackLocked(primaryKey, startTS)
	primaryRef, primaryLocked := refs[primaryKey]

	keysSet := make(map[Key]struct{}, len(refs)+1)
	for key := range refs {
		keysSet[key] = struct{}{}
	}
	keysSet[primaryKey] = struct{}{}
	if primaryLocked && primaryRef.lock.UseAsyncCommit {
		for _, key := range primaryRef.lock.Secondaries {
			keysSet[key] = struct{}{}
		}
	}

	if primaryRolledBack {
		keys := sortedKeys(keysSet)
		if err := s.rollbackResolvedLocked(startTS, keys, refs); err != nil {
			return ResolveResult{Outcome: ResolvePending}, err
		}
		return ResolveResult{
			Outcome: ResolveRolledBack,
			Keys:    keys,
			Async:   primaryLocked && primaryRef.lock.UseAsyncCommit,
			Expired: anyExpired(refs, now),
			Reason:  ResolveReasonPrimaryRolledBack,
		}, nil
	}

	if primaryLocked && primaryRef.lock.UseAsyncCommit {
		return s.resolveAsyncLocked(startTS, now, primaryKey, primaryRef.lock, primaryRec,
			primaryCommitted, refs, keysSet)
	}

	if primaryCommitted {
		keys := sortedKeys(keysSet)
		finalTS := primaryRec.CommitTS
		async := false
		for _, ref := range refs {
			if ref.lock.MinCommitTS > finalTS {
				finalTS = ref.lock.MinCommitTS
			}
			if ref.lock.UseAsyncCommit {
				async = true
			}
		}
		if err := s.commitResolvedLocked(startTS, finalTS, keys, refs); err != nil {
			return ResolveResult{Outcome: ResolvePending}, err
		}
		return ResolveResult{
			Outcome:  ResolveCommitted,
			CommitTS: finalTS,
			Keys:     keys,
			Async:    async,
			Expired:  anyExpired(refs, now),
			Reason:   ResolveReasonPrimaryCommitted,
		}, nil
	}

	if primaryLocked {
		if !primaryRef.lock.Expired(now) {
			return ResolveResult{
				Outcome: ResolvePending,
				Keys:    sortedKeys(keysSet),
				Expired: false,
				Reason:  "non-async primary has no commit record",
			}, fmt.Errorf(
				"%w: primary %q is non-async and not yet committed",
				ErrLockPending, primaryKey,
			)
		}
		keys := sortedKeys(keysSet)
		if err := s.rollbackResolvedLocked(startTS, keys, refs); err != nil {
			return ResolveResult{Outcome: ResolvePending}, err
		}
		return ResolveResult{
			Outcome: ResolveRolledBack,
			Keys:    keys,
			Async:   false,
			Expired: true,
			Reason:  ResolveReasonNonAsyncExpired,
		}, nil
	}

	// No primary lock and no primary write record. A secondary-only residue is
	// safe to roll back only after every observed lock has expired.
	keys := sortedKeys(keysSet)
	if allExpired(refs, now) {
		if err := s.rollbackResolvedLocked(startTS, keys, refs); err != nil {
			return ResolveResult{Outcome: ResolvePending}, err
		}
		return ResolveResult{
			Outcome: ResolveRolledBack,
			Keys:    keys,
			Expired: true,
			Reason:  ResolveReasonExpiredWithoutPrimary,
		}, nil
	}
	return ResolveResult{
		Outcome: ResolvePending,
		Keys:    keys,
		Reason:  "primary lock and primary write record are both missing",
	}, fmt.Errorf(
		"%w: primary %q has neither a lock nor a write record",
		ErrLockPending, primaryKey,
	)
}

func (s *Store) resolveAsyncLocked(
	startTS uint64,
	now time.Time,
	primaryKey Key,
	primaryLock Lock,
	primaryRec WriteRecord,
	primaryCommitted bool,
	refs map[Key]lockRef,
	keysSet map[Key]struct{},
) (ResolveResult, error) {
	keys := sortedKeys(keysSet)
	secondaryKeys := make(map[Key]struct{}, len(primaryLock.Secondaries))
	for _, key := range primaryLock.Secondaries {
		secondaryKeys[key] = struct{}{}
	}
	// Include any lock from the same transaction even if the primary's list is
	// incomplete; recovery must never silently leave a live lock behind.
	for key := range refs {
		if key != primaryKey {
			secondaryKeys[key] = struct{}{}
		}
	}

	finalTS := maxTimestamp(startTS+1, primaryLock.MinCommitTS)
	if primaryCommitted && primaryRec.CommitTS > finalTS {
		finalTS = primaryRec.CommitTS
	}
	missing := false
	rollbackRecord := false
	expired := anyExpired(refs, now)

	for key := range secondaryKeys {
		shard := s.ShardForKey(key)
		if shard.hasRollbackLocked(key, startTS) {
			rollbackRecord = true
		}
		ref, locked := refs[key]
		if locked {
			if ref.lock.Primary != primaryKey {
				return ResolveResult{Outcome: ResolvePending}, fmt.Errorf(
					"%w: secondary %q belongs to primary %q", ErrLockConflict, key, ref.lock.Primary,
				)
			}
			if ref.lock.MinCommitTS > finalTS {
				finalTS = ref.lock.MinCommitTS
			}
			continue
		}

		if lock := shard.locks[key]; lock != nil && lock.StartTS != startTS {
			return ResolveResult{Outcome: ResolvePending}, fmt.Errorf(
				"%w: secondary %q is locked by start_ts %d", ErrLockConflict, key, lock.StartTS,
			)
		}
		if record, ok := shard.committedWriteLocked(key, startTS); ok {
			if record.CommitTS > finalTS {
				finalTS = record.CommitTS
			}
			continue
		}
		missing = true
	}

	if rollbackRecord || missing {
		reason := ResolveReasonSecondaryMissing
		if rollbackRecord {
			reason = ResolveReasonRollbackRecord
		}
		if err := s.rollbackResolvedLocked(startTS, keys, refs); err != nil {
			return ResolveResult{Outcome: ResolvePending}, err
		}
		return ResolveResult{
			Outcome: ResolveRolledBack,
			Keys:    keys,
			Async:   true,
			Expired: expired,
			Reason:  reason,
		}, nil
	}

	if err := s.commitResolvedLocked(startTS, finalTS, keys, refs); err != nil {
		return ResolveResult{Outcome: ResolvePending}, err
	}
	reason := ResolveReasonAsyncAllPresent
	if primaryCommitted && len(refs) == 1 {
		reason = ResolveReasonAsyncAlreadyCommitted
	}
	return ResolveResult{
		Outcome:  ResolveCommitted,
		CommitTS: finalTS,
		Keys:     keys,
		Async:    true,
		Expired:  expired,
		Reason:   reason,
	}, nil
}

func (s *Store) commitResolvedLocked(
	startTS uint64,
	finalTS uint64,
	keys []Key,
	refs map[Key]lockRef,
) error {
	if finalTS <= startTS {
		finalTS = startTS + 1
	}
	for _, key := range keys {
		shard := s.ShardForKey(key)
		if lock := shard.locks[key]; lock != nil && lock.StartTS != startTS {
			return fmt.Errorf(
				"%w: key %q is locked by start_ts %d", ErrLockConflict, key, lock.StartTS,
			)
		}
	}
	for _, key := range keys {
		ref, locked := refs[key]
		if !locked {
			continue
		}
		kind := WriteKindPut
		value := cloneBytes(ref.lock.Value)
		if ref.lock.Op == OpDelete {
			kind = WriteKindDelete
			value = nil
		}
		ref.shard.appendWriteLocked(key, WriteRecord{
			Kind:     kind,
			StartTS:  startTS,
			CommitTS: finalTS,
			Value:    value,
		})
		if kind == WriteKindPut {
			ref.shard.defaults[key] = cloneBytes(value)
		} else {
			delete(ref.shard.defaults, key)
		}
		delete(ref.shard.locks, key)
	}
	return nil
}

func (s *Store) rollbackResolvedLocked(
	startTS uint64,
	keys []Key,
	refs map[Key]lockRef,
) error {
	for _, key := range keys {
		shard := s.ShardForKey(key)
		if lock := shard.locks[key]; lock != nil && lock.StartTS != startTS {
			return fmt.Errorf(
				"%w: key %q is locked by start_ts %d", ErrLockConflict, key, lock.StartTS,
			)
		}
	}
	for _, key := range keys {
		if ref, ok := refs[key]; ok {
			delete(ref.shard.locks, key)
		}
		shard := s.ShardForKey(key)
		shard.appendWriteLocked(key, WriteRecord{
			Kind:     WriteKindRollback,
			StartTS:  startTS,
			CommitTS: startTS,
		})
	}
	return nil
}

func anyExpired(refs map[Key]lockRef, now time.Time) bool {
	for _, ref := range refs {
		if ref.lock.Expired(now) {
			return true
		}
	}
	return false
}

func allExpired(refs map[Key]lockRef, now time.Time) bool {
	if len(refs) == 0 {
		return false
	}
	for _, ref := range refs {
		if !ref.lock.Expired(now) {
			return false
		}
	}
	return true
}

func sortedKeys(set map[Key]struct{}) []Key {
	keys := make([]Key, 0, len(set))
	for key := range set {
		keys = append(keys, key)
	}
	sort.Slice(keys, func(i, j int) bool { return keys[i] < keys[j] })
	return keys
}
