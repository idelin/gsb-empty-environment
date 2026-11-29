package percolator

import (
	"fmt"
	"time"
)

// Key is a user key. Percolator metadata is stored separately per key.
type Key string

// ShardID identifies one independently timestamped MVCC shard/region.
type ShardID string

// Op is the operation represented by a lock.
type Op uint8

const (
	OpPut Op = iota
	OpDelete
)

func (o Op) String() string {
	switch o {
	case OpPut:
		return "put"
	case OpDelete:
		return "delete"
	default:
		return fmt.Sprintf("op(%d)", o)
	}
}

// WriteKind is the type of a committed MVCC write record.
type WriteKind uint8

const (
	WriteKindPut WriteKind = iota
	WriteKindDelete
	WriteKindRollback
)

func (k WriteKind) String() string {
	switch k {
	case WriteKindPut:
		return "put"
	case WriteKindDelete:
		return "delete"
	case WriteKindRollback:
		return "rollback"
	default:
		return fmt.Sprintf("write-kind(%d)", k)
	}
}

// WriteRecord is one entry in the Write column. Rollback protection records use
// CommitTS == StartTS and never become visible to snapshot reads.
type WriteRecord struct {
	Kind     WriteKind
	StartTS  uint64
	CommitTS uint64
	Value    []byte
}

// WriteIntent describes one key written by a transaction.
type WriteIntent struct {
	Key   Key
	Op    Op
	Value []byte
}

// PutIntent is a convenience constructor for a put.
func PutIntent(key Key, value []byte) WriteIntent {
	return WriteIntent{Key: key, Op: OpPut, Value: cloneBytes(value)}
}

// DeleteIntent is a convenience constructor for a delete.
func DeleteIntent(key Key) WriteIntent {
	return WriteIntent{Key: key, Op: OpDelete}
}

// Lock is a Percolator lock. Async commit primary locks contain the complete
// set of secondary keys. Secondary locks carry their own min_commit_ts.
type Lock struct {
	Key            Key
	Primary        Key
	StartTS        uint64
	MinCommitTS    uint64
	TTL            time.Duration
	CreatedAt      time.Time
	Op             Op
	Value          []byte
	UseAsyncCommit bool
	Secondaries    []Key
}

// Expired reports whether the lock is past its TTL. A zero TTL is treated as
// no expiration.
func (l Lock) Expired(now time.Time) bool {
	if l.TTL <= 0 || l.CreatedAt.IsZero() {
		return false
	}
	return !now.Before(l.CreatedAt.Add(l.TTL))
}

// IsPrimary reports whether this is the transaction's primary lock.
func (l Lock) IsPrimary() bool {
	return l.Key == l.Primary
}

// PrewriteOptions controls conflict checking and the optional fast paths.
type PrewriteOptions struct {
	// Primary selects the primary key. If empty, the first intent is primary.
	Primary Key
	// ClientMinCommitTS is the coordinator's lower bound for async commit.
	ClientMinCommitTS uint64
	// MaxCommitTS bounds async commit and 1PC. Zero means no bound.
	MaxCommitTS uint64
	// UseAsyncCommit asks for the one-round-trip async commit path.
	UseAsyncCommit bool
	// OnePC asks for the atomic single-shard path.
	OnePC bool
	// TTL controls lock expiration. Zero means locks never expire.
	TTL time.Duration
}

// PrewriteResult describes the path selected by Prewrite.
type PrewriteResult struct {
	// MinCommitTS is max(all shard min_commit_ts) for a successful async commit.
	MinCommitTS uint64
	// CommitTS is set when 1PC committed the transaction during prewrite.
	CommitTS uint64
	// UseAsyncCommit is the effective async-commit decision.
	UseAsyncCommit bool
	// OnePC reports that the transaction committed without writing locks.
	OnePC bool
	// Committed reports that 1PC completed the transaction.
	Committed bool
	// Fallback reports that a requested optimization was disabled.
	Fallback bool
	// FallbackReason explains a fallback, if any.
	FallbackReason string
	// MinCommitTSByShard records the async lower bound returned by each shard.
	MinCommitTSByShard map[ShardID]uint64
}

// CommitOptions controls commit record application.
type CommitOptions struct {
	// CommitTS is the coordinator commit timestamp. Zero selects a safe value.
	CommitTS uint64
	// LeaveLocks models an async-commit coordinator that returned success to the
	// client before writing the primary commit record. It is intentionally useful
	// for crash-recovery tests.
	LeaveLocks bool
}

// CommitResult is the effective decision made during commit.
type CommitResult struct {
	CommitTS    uint64
	AsyncCommit bool
	OnePC       bool
	LocksRemain bool
	ResolvedBy  string
}

// TxnState is the coordinator-visible state of a transaction.
type TxnState uint8

const (
	TxnActive TxnState = iota
	TxnPrewritten
	TxnCommitted
	TxnRolledBack
)

func (s TxnState) String() string {
	switch s {
	case TxnActive:
		return "active"
	case TxnPrewritten:
		return "prewritten"
	case TxnCommitted:
		return "committed"
	case TxnRolledBack:
		return "rolled-back"
	default:
		return fmt.Sprintf("txn-state(%d)", s)
	}
}

// ResolveOutcome is the deterministic final state derived by ResolveLock.
type ResolveOutcome uint8

const (
	ResolveCommitted ResolveOutcome = iota
	ResolveRolledBack
	ResolveNoop
	ResolvePending
)

func (o ResolveOutcome) String() string {
	switch o {
	case ResolveCommitted:
		return "committed"
	case ResolveRolledBack:
		return "rolled-back"
	case ResolveNoop:
		return "no-op"
	case ResolvePending:
		return "pending"
	default:
		return fmt.Sprintf("resolve-outcome(%d)", o)
	}
}

const (
	ResolveReasonAsyncAllPresent       = "async-all-present"
	ResolveReasonAsyncAlreadyCommitted = "async-already-committed"
	ResolveReasonSecondaryMissing      = "secondary-missing"
	ResolveReasonRollbackRecord        = "rollback-record"
	ResolveReasonPrimaryCommitted      = "primary-committed"
	ResolveReasonPrimaryRolledBack     = "primary-rolled-back"
	ResolveReasonNonAsyncExpired       = "non-async-expired"
	ResolveReasonExpiredWithoutPrimary = "expired-without-primary"
	ResolveReasonAlreadyResolved       = "already-resolved"
)

// ResolveResult records why recovery selected an outcome.
type ResolveResult struct {
	Outcome  ResolveOutcome
	CommitTS uint64
	Keys     []Key
	Async    bool
	Expired  bool
	Reason   string
}
