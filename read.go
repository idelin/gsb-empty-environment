package percolator

import (
	"fmt"
)

// ReadOptions controls a snapshot read. A non-zero MinCommitTS marks an
// explicitly constrained metadata check: it reads at StartTS but deliberately
// does not advance the shard's max_ts.
type ReadOptions struct {
	StartTS     uint64
	MinCommitTS uint64
}

// Snapshot is a read timestamp bound to a store.
type Snapshot struct {
	store *Store
	ts    uint64
}

// Snapshot creates a snapshot at ts.
func (s *Store) Snapshot(ts uint64) *Snapshot {
	return &Snapshot{store: s, ts: ts}
}

// Timestamp returns the snapshot timestamp.
func (snap *Snapshot) Timestamp() uint64 { return snap.ts }

// Get reads a key at the snapshot timestamp.
func (snap *Snapshot) Get(key Key) ([]byte, bool, error) {
	return snap.store.Get(key, snap.ts)
}

// GetWithOptions reads with explicit options.
func (snap *Snapshot) GetWithOptions(key Key, opts ReadOptions) ([]byte, bool, error) {
	return snap.store.GetWithOptions(key, opts)
}

// Get reads the latest committed version visible at startTS. A regular snapshot
// read always advances the target shard's max_ts before returning.
func (s *Store) Get(key Key, startTS uint64) ([]byte, bool, error) {
	return s.GetWithOptions(key, ReadOptions{StartTS: startTS})
}

// GetWithOptions performs a snapshot read. Unless MinCommitTS is non-zero, the
// target shard's max_ts is advanced to at least StartTS.
func (s *Store) GetWithOptions(key Key, opts ReadOptions) ([]byte, bool, error) {
	if key == "" {
		return nil, false, fmt.Errorf("%w: empty key", ErrInvalidTxn)
	}

	for attempt := 0; attempt < 4; attempt++ {
		shard := s.ShardForKey(key)
		if shard == nil {
			return nil, false, fmt.Errorf("%w: no shard for key %q", ErrInvalidTxn, key)
		}

		shard.mu.Lock()
		if opts.MinCommitTS == 0 && opts.StartTS > shard.maxTS {
			shard.maxTS = opts.StartTS
		}
		lock := shard.locks[key]
		var lockCopy *Lock
		if lock != nil {
			copied := cloneLock(*lock)
			lockCopy = &copied
		}
		shard.mu.Unlock()

		if lockCopy != nil && lockCopy.StartTS < opts.StartTS {
			if _, err := s.ResolveLock(lockCopy.StartTS); err != nil {
				return nil, false, err
			}
			continue
		}

		shard.mu.RLock()
		value, ok := shard.snapshotValueLocked(key, opts.StartTS)
		shard.mu.RUnlock()
		return value, ok, nil
	}
	return nil, false, fmt.Errorf("%w: key %q remained locked", ErrLockPending, key)
}

// GetForCommitCheck is the explicit constrained read used by integration code
// that already carries a min_commit_ts. It never advances max_ts.
func (s *Store) GetForCommitCheck(key Key, readTS, minCommitTS uint64) ([]byte, bool, error) {
	return s.GetWithOptions(key, ReadOptions{StartTS: readTS, MinCommitTS: minCommitTS})
}

// AdvanceMaxTS advances one shard's max_ts. It is useful when a higher layer
// already knows that a read timestamp was served.
func (s *Store) AdvanceMaxTS(id ShardID, ts uint64) (uint64, bool) {
	shard, ok := s.Shard(id)
	if !ok {
		return 0, false
	}
	return shard.AdvanceMaxTS(ts), true
}

func (sh *Shard) snapshotValueLocked(key Key, startTS uint64) ([]byte, bool) {
	var visible *WriteRecord
	for i := range sh.writes[key] {
		record := &sh.writes[key][i]
		if record.Kind == WriteKindRollback || record.CommitTS > startTS {
			continue
		}
		if sh.hasRollbackLocked(key, record.StartTS) {
			continue
		}
		if visible == nil || record.CommitTS > visible.CommitTS {
			visible = record
		}
	}
	if visible == nil || visible.Kind == WriteKindDelete {
		return nil, false
	}
	return cloneBytes(visible.Value), true
}
