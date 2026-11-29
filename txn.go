package percolator

import (
	"fmt"
	"sort"
	"sync"
	"time"
)

// Txn is a coordinator-side transaction handle.
type Txn struct {
	store   *Store
	startTS uint64

	mu sync.Mutex

	state       TxnState
	primary     Key
	keys        []Key
	shardIDs    map[Key]ShardID
	useAsync    bool
	onePC       bool
	minCommitTS uint64
	maxCommitTS uint64
	locksRemain bool
}

// Begin starts a transaction at startTS.
func (s *Store) Begin(startTS uint64) *Txn {
	return &Txn{
		store:    s,
		startTS:  startTS,
		state:    TxnActive,
		shardIDs: make(map[Key]ShardID),
	}
}

// BeginTxn is an alias for Begin.
func (s *Store) BeginTxn(startTS uint64) *Txn { return s.Begin(startTS) }

// StartTS returns the transaction's start timestamp.
func (tx *Txn) StartTS() uint64 { return tx.startTS }

// Primary returns the selected primary key.
func (tx *Txn) Primary() Key {
	tx.mu.Lock()
	defer tx.mu.Unlock()
	return tx.primary
}

// State returns the coordinator-visible transaction state.
func (tx *Txn) State() TxnState {
	tx.mu.Lock()
	defer tx.mu.Unlock()
	return tx.state
}

// UseAsyncCommit reports the effective async-commit decision after prewrite.
func (tx *Txn) UseAsyncCommit() bool {
	tx.mu.Lock()
	defer tx.mu.Unlock()
	return tx.useAsync
}

// MinCommitTS returns the async-commit lower bound selected during prewrite.
func (tx *Txn) MinCommitTS() uint64 {
	tx.mu.Lock()
	defer tx.mu.Unlock()
	return tx.minCommitTS
}

// Prewrite validates all intents, then either commits atomically with 1PC,
// writes async-commit locks, or falls back to ordinary two-phase commit.
func (tx *Txn) Prewrite(intents []WriteIntent, opts PrewriteOptions) (PrewriteResult, error) {
	tx.mu.Lock()
	defer tx.mu.Unlock()

	var result PrewriteResult
	if tx.state != TxnActive {
		return result, fmt.Errorf("%w: state is %s", ErrAlreadyFinalized, tx.state)
	}
	if tx.startTS == 0 {
		return result, fmt.Errorf("%w: zero start_ts", ErrInvalidTimestamp)
	}
	normalized, keys, primary, err := normalizeIntents(intents, opts.Primary)
	if err != nil {
		return result, err
	}

	shards, shardIDs, err := tx.resolveShards(keys)
	if err != nil {
		return result, err
	}
	unlock := tx.store.lockShards(shards)
	defer unlock()

	for _, intent := range normalized {
		shard := findShard(shards, shardIDs[intent.Key])
		if err := checkPrewriteConflict(shard, intent.Key, tx.startTS); err != nil {
			return result, err
		}
	}

	tx.primary = primary
	tx.keys = append([]Key(nil), keys...)
	tx.shardIDs = shardIDs
	tx.maxCommitTS = opts.MaxCommitTS

	createdAt := tx.store.nowTime()
	onePCCommitTS := uint64(0)
	onePCReason := ""
	if opts.OnePC {
		if len(shards) == 1 {
			shard := shards[0]
			onePCCommitTS = maxTimestamp(tx.startTS+1, opts.ClientMinCommitTS, shard.maxTS+1)
			if exceedsLimit(onePCCommitTS, opts.MaxCommitTS) {
				onePCReason = "1pc commit_ts exceeds max_commit_ts"
			} else {
				tx.applyCommitLocked(finalIntents(normalized), onePCCommitTS)
				tx.state = TxnCommitted
				tx.onePC = true
				result.CommitTS = onePCCommitTS
				result.OnePC = true
				result.Committed = true
				return result, nil
			}
		} else {
			onePCReason = "keys span multiple shards"
		}
	}

	if opts.UseAsyncCommit {
		byShard := make(map[ShardID]uint64, len(shards))
		allMin := tx.startTS + 1
		if opts.ClientMinCommitTS > allMin {
			allMin = opts.ClientMinCommitTS
		}
		for _, shard := range shards {
			minCommitTS := maxTimestamp(
				tx.startTS+1,
				opts.ClientMinCommitTS,
				shard.maxTS+1,
			)
			byShard[shard.id] = minCommitTS
			if minCommitTS > allMin {
				allMin = minCommitTS
			}
		}
		result.MinCommitTSByShard = byShard
		result.MinCommitTS = allMin
		if exceedsLimit(allMin, opts.MaxCommitTS) {
			result.Fallback = true
			result.FallbackReason = "async min_commit_ts exceeds max_commit_ts"
			if onePCReason != "" {
				result.FallbackReason += "; " + onePCReason
			}
			// Explicitly disable async commit. The locks below carry no
			// async-commit marker and recovery must use the ordinary 2PC path.
			tx.writeLocksLocked(finalIntents(normalized), createdAt, opts.TTL, false, nil, nil)
			tx.state = TxnPrewritten
			return result, nil
		}
		tx.useAsync = true
		tx.minCommitTS = allMin
		tx.writeLocksLocked(
			finalIntents(normalized),
			createdAt,
			opts.TTL,
			true,
			secondaries(primary, keys),
			byShard,
		)
		tx.state = TxnPrewritten
		result.UseAsyncCommit = true
		if onePCReason != "" {
			result.Fallback = true
			result.FallbackReason = onePCReason
		}
		return result, nil
	}

	tx.writeLocksLocked(finalIntents(normalized), createdAt, opts.TTL, false, nil, nil)
	tx.state = TxnPrewritten
	if onePCReason != "" {
		result.Fallback = true
		result.FallbackReason = onePCReason
	}
	return result, nil
}

// PrewriteValues is a map-based convenience wrapper for put-only transactions.
func (tx *Txn) PrewriteValues(writes map[string][]byte, opts PrewriteOptions) (PrewriteResult, error) {
	keys := make([]string, 0, len(writes))
	for key := range writes {
		keys = append(keys, key)
	}
	sort.Strings(keys)
	intents := make([]WriteIntent, 0, len(keys))
	for _, key := range keys {
		intents = append(intents, PutIntent(Key(key), writes[key]))
	}
	return tx.Prewrite(intents, opts)
}

// PrewriteMap is an alias for PrewriteValues.
func (tx *Txn) PrewriteMap(writes map[string][]byte, opts PrewriteOptions) (PrewriteResult, error) {
	return tx.PrewriteValues(writes, opts)
}

// Commit applies commit records. With no argument it derives a safe commit
// timestamp. For async transactions the timestamp is at least min_commit_ts.
func (tx *Txn) Commit(commitTS ...uint64) (CommitResult, error) {
	var ts uint64
	if len(commitTS) > 0 {
		ts = commitTS[0]
	}
	return tx.CommitWithOptions(CommitOptions{CommitTS: ts})
}

// CommitWithOptions applies commit records or deliberately leaves async locks
// for recovery when LeaveLocks is set.
func (tx *Txn) CommitWithOptions(opts CommitOptions) (CommitResult, error) {
	tx.mu.Lock()
	defer tx.mu.Unlock()

	var result CommitResult
	if tx.state == TxnRolledBack {
		return result, fmt.Errorf("%w: transaction rolled back", ErrAlreadyFinalized)
	}
	if tx.onePC {
		result.CommitTS = tx.onePCTimestampLocked()
		result.OnePC = true
		return result, nil
	}
	if tx.state != TxnPrewritten && !tx.locksRemain {
		if tx.state == TxnCommitted {
			result.CommitTS = tx.minCommitTS
			result.AsyncCommit = tx.useAsync
			return result, nil
		}
		return result, fmt.Errorf("%w: state is %s", ErrNotPrewritten, tx.state)
	}
	if opts.LeaveLocks && !tx.useAsync {
		return result, fmt.Errorf("%w: LeaveLocks requires async commit", ErrInvalidTxn)
	}

	shards, shardIDs, err := tx.resolveShards(tx.keys)
	if err != nil {
		return result, err
	}
	unlock := tx.store.lockShards(shards)
	defer unlock()

	commitTS := opts.CommitTS
	maxObserved := uint64(0)
	for _, shard := range shards {
		if shard.maxTS > maxObserved {
			maxObserved = shard.maxTS
		}
	}
	if commitTS == 0 {
		switch {
		case tx.useAsync:
			commitTS = tx.minCommitTS
		default:
			commitTS = maxTimestamp(tx.startTS+1, maxObserved+1)
		}
	}
	if tx.useAsync && commitTS < tx.minCommitTS {
		commitTS = tx.minCommitTS
	}
	if commitTS <= tx.startTS {
		return result, fmt.Errorf(
			"%w: commit_ts %d must be greater than start_ts %d",
			ErrInvalidTimestamp, commitTS, tx.startTS,
		)
	}
	if tx.useAsync && exceedsLimit(commitTS, tx.maxCommitTS) {
		return result, fmt.Errorf(
			"%w: async commit_ts %d exceeds max_commit_ts %d",
			ErrInvalidTimestamp, commitTS, tx.maxCommitTS,
		)
	}

	allCommitted := true
	for _, key := range tx.keys {
		shard := findShard(shards, shardIDs[key])
		lock, locked := shard.locks[key]
		if locked {
			if lock.StartTS != tx.startTS || canonicalPrimary(*lock) != tx.primary {
				return result, fmt.Errorf("%w: key %q has a foreign lock", ErrLockConflict, key)
			}
			if shard.hasRollbackLocked(key, tx.startTS) {
				return result, fmt.Errorf("%w: key %q", ErrProtectedRollback, key)
			}
			allCommitted = false
			continue
		}
		if record, ok := shard.committedWriteLocked(key, tx.startTS); ok {
			if record.CommitTS > commitTS {
				commitTS = record.CommitTS
			}
			continue
		}
		if shard.hasRollbackLocked(key, tx.startTS) {
			return result, fmt.Errorf("%w: key %q", ErrProtectedRollback, key)
		}
		return result, fmt.Errorf("%w: key %q has no lock or commit record", ErrNotPrewritten, key)
	}
	if allCommitted {
		tx.state = TxnCommitted
		tx.locksRemain = false
		tx.minCommitTS = commitTS
		result.CommitTS = commitTS
		result.AsyncCommit = tx.useAsync
		result.ResolvedBy = "existing-commit-records"
		return result, nil
	}
	if opts.LeaveLocks {
		tx.state = TxnCommitted
		tx.locksRemain = true
		tx.minCommitTS = commitTS
		result.CommitTS = commitTS
		result.AsyncCommit = true
		result.LocksRemain = true
		result.ResolvedBy = "async-ack-before-primary-commit"
		return result, nil
	}

	for _, key := range tx.keys {
		shard := findShard(shards, shardIDs[key])
		lock := shard.locks[key]
		if lock == nil {
			continue
		}
		kind := WriteKindPut
		value := cloneBytes(lock.Value)
		if lock.Op == OpDelete {
			kind = WriteKindDelete
			value = nil
		}
		shard.appendWriteLocked(key, WriteRecord{
			Kind:     kind,
			StartTS:  tx.startTS,
			CommitTS: commitTS,
			Value:    value,
		})
		if kind == WriteKindPut {
			shard.defaults[key] = cloneBytes(value)
		} else {
			delete(shard.defaults, key)
		}
		delete(shard.locks, key)
	}
	tx.state = TxnCommitted
	tx.locksRemain = false
	tx.minCommitTS = commitTS
	result.CommitTS = commitTS
	result.AsyncCommit = tx.useAsync
	result.ResolvedBy = "coordinator"
	return result, nil
}

// Rollback aborts a prewritten transaction and leaves rollback protection on
// every key so a delayed prewrite cannot resurrect it.
func (tx *Txn) Rollback() error {
	tx.mu.Lock()
	defer tx.mu.Unlock()

	if tx.state == TxnCommitted {
		return fmt.Errorf("%w: transaction committed", ErrAlreadyFinalized)
	}
	if tx.state == TxnRolledBack {
		return nil
	}
	if tx.state == TxnActive || len(tx.keys) == 0 {
		tx.state = TxnRolledBack
		return nil
	}

	shards, shardIDs, err := tx.resolveShards(tx.keys)
	if err != nil {
		return err
	}
	unlock := tx.store.lockShards(shards)
	defer unlock()

	if err := tx.validateOwnLocksLocked(shards, shardIDs); err != nil {
		return err
	}
	for _, key := range tx.keys {
		shard := findShard(shards, shardIDs[key])
		if _, committed := shard.committedWriteLocked(key, tx.startTS); committed {
			tx.state = TxnCommitted
			return fmt.Errorf("%w: key %q was already committed", ErrAlreadyFinalized, key)
		}
	}
	if err := tx.rollbackLocked(shards, shardIDs, tx.keys); err != nil {
		return err
	}
	tx.state = TxnRolledBack
	tx.locksRemain = false
	return nil
}

func (tx *Txn) onePCTimestampLocked() uint64 {
	if len(tx.keys) == 0 {
		return tx.minCommitTS
	}
	shard := tx.store.ShardForKey(tx.keys[0])
	if shard == nil {
		return tx.minCommitTS
	}
	shard.mu.RLock()
	defer shard.mu.RUnlock()
	var ts uint64
	for _, key := range tx.keys {
		if record, ok := shard.committedWriteLocked(key, tx.startTS); ok && record.CommitTS > ts {
			ts = record.CommitTS
		}
	}
	if ts == 0 {
		ts = tx.minCommitTS
	}
	return ts
}

func (tx *Txn) resolveShards(keys []Key) ([]*Shard, map[Key]ShardID, error) {
	byID := make(map[ShardID]*Shard, len(keys))
	shardIDs := make(map[Key]ShardID, len(keys))
	for _, key := range keys {
		if key == "" {
			return nil, nil, fmt.Errorf("%w: empty key", ErrInvalidTxn)
		}
		shard, id := tx.store.shardForKey(key)
		if shard == nil {
			return nil, nil, fmt.Errorf("%w: no shard for key %q", ErrInvalidTxn, key)
		}
		shardIDs[key] = id
		byID[id] = shard
	}
	shards := make([]*Shard, 0, len(byID))
	for _, shard := range byID {
		shards = append(shards, shard)
	}
	sort.Slice(shards, func(i, j int) bool { return shards[i].id < shards[j].id })
	return shards, shardIDs, nil
}

func (tx *Txn) writeLocksLocked(
	intents map[Key]WriteIntent,
	createdAt time.Time,
	ttl time.Duration,
	async bool,
	secondaries []Key,
	minByShard map[ShardID]uint64,
) {
	for key, intent := range intents {
		shard := tx.store.ShardForKey(key)
		lock := Lock{
			Key:            key,
			Primary:        tx.primary,
			StartTS:        tx.startTS,
			TTL:            ttl,
			CreatedAt:      createdAt,
			Op:             intent.Op,
			Value:          cloneBytes(intent.Value),
			UseAsyncCommit: async,
		}
		if async {
			lock.MinCommitTS = minByShard[shard.id]
			if key == tx.primary {
				lock.Secondaries = append([]Key(nil), secondaries...)
			}
		}
		shard.locks[key] = &lock
	}
}

func (tx *Txn) applyCommitLocked(intents map[Key]WriteIntent, commitTS uint64) {
	for key, intent := range intents {
		shard := tx.store.ShardForKey(key)
		kind := WriteKindPut
		value := cloneBytes(intent.Value)
		if intent.Op == OpDelete {
			kind = WriteKindDelete
			value = nil
		}
		shard.appendWriteLocked(key, WriteRecord{
			Kind:     kind,
			StartTS:  tx.startTS,
			CommitTS: commitTS,
			Value:    value,
		})
		if kind == WriteKindPut {
			shard.defaults[key] = cloneBytes(value)
		} else {
			delete(shard.defaults, key)
		}
	}
	tx.minCommitTS = commitTS
}

func (tx *Txn) validateOwnLocksLocked(shards []*Shard, shardIDs map[Key]ShardID) error {
	for _, key := range tx.keys {
		shard := findShard(shards, shardIDs[key])
		lock := shard.locks[key]
		if lock != nil && (lock.StartTS != tx.startTS || canonicalPrimary(*lock) != tx.primary) {
			return fmt.Errorf("%w: key %q has a foreign lock", ErrLockConflict, key)
		}
	}
	return nil
}

func (tx *Txn) rollbackLocked(shards []*Shard, shardIDs map[Key]ShardID, keys []Key) error {
	for _, key := range keys {
		shard := findShard(shards, shardIDs[key])
		if lock := shard.locks[key]; lock != nil {
			if lock.StartTS != tx.startTS {
				return fmt.Errorf("%w: key %q has a foreign lock", ErrLockConflict, key)
			}
			delete(shard.locks, key)
		}
		shard.appendWriteLocked(key, WriteRecord{
			Kind:     WriteKindRollback,
			StartTS:  tx.startTS,
			CommitTS: tx.startTS,
		})
	}
	return nil
}

func normalizeIntents(intents []WriteIntent, requestedPrimary Key) (map[Key]WriteIntent, []Key, Key, error) {
	if len(intents) == 0 {
		return nil, nil, "", fmt.Errorf("%w: no intents", ErrInvalidTxn)
	}
	normalized := make(map[Key]WriteIntent, len(intents))
	keys := make([]Key, 0, len(intents))
	for _, intent := range intents {
		if intent.Key == "" {
			return nil, nil, "", fmt.Errorf("%w: empty key", ErrInvalidTxn)
		}
		if intent.Op != OpPut && intent.Op != OpDelete {
			return nil, nil, "", fmt.Errorf("%w: invalid op for key %q", ErrInvalidTxn, intent.Key)
		}
		if _, exists := normalized[intent.Key]; exists {
			return nil, nil, "", fmt.Errorf("%w: duplicate key %q", ErrInvalidTxn, intent.Key)
		}
		intent.Value = cloneBytes(intent.Value)
		if intent.Op == OpDelete {
			intent.Value = nil
		}
		normalized[intent.Key] = intent
		keys = append(keys, intent.Key)
	}
	primary := requestedPrimary
	if primary == "" {
		primary = keys[0]
	}
	if _, ok := normalized[primary]; !ok {
		return nil, nil, "", fmt.Errorf("%w: primary %q is not an intent", ErrInvalidTxn, primary)
	}
	return normalized, keys, primary, nil
}

func checkPrewriteConflict(shard *Shard, key Key, startTS uint64) error {
	if lock := shard.locks[key]; lock != nil {
		return fmt.Errorf("%w: key %q is locked by start_ts %d", ErrLockExists, key, lock.StartTS)
	}
	if shard.hasRollbackLocked(key, startTS) {
		return fmt.Errorf("%w: key %q start_ts %d", ErrProtectedRollback, key, startTS)
	}
	for _, record := range shard.writes[key] {
		if record.Kind == WriteKindRollback {
			continue
		}
		if record.CommitTS >= startTS {
			return fmt.Errorf(
				"%w: key %q has commit_ts %d >= start_ts %d",
				ErrWriteConflict, key, record.CommitTS, startTS,
			)
		}
	}
	return nil
}

func finalIntents(in map[Key]WriteIntent) map[Key]WriteIntent {
	out := make(map[Key]WriteIntent, len(in))
	for key, intent := range in {
		intent.Value = cloneBytes(intent.Value)
		out[key] = intent
	}
	return out
}

func secondaries(primary Key, keys []Key) []Key {
	out := make([]Key, 0, len(keys)-1)
	for _, key := range keys {
		if key != primary {
			out = append(out, key)
		}
	}
	return out
}

func maxTimestamp(values ...uint64) uint64 {
	var max uint64
	for _, value := range values {
		if value > max {
			max = value
		}
	}
	return max
}

func findShard(shards []*Shard, id ShardID) *Shard {
	for _, shard := range shards {
		if shard.id == id {
			return shard
		}
	}
	return nil
}

func exceedsLimit(value, limit uint64) bool {
	return limit != 0 && value > limit
}
