// Package percolator implements an in-memory Percolator coordinator with
// multi-shard MVCC storage, Async Commit, and single-shard 1PC.
//
// Each shard owns three MVCC columns (Lock, Write, Default) plus a monotonic
// max_ts tracker. Ordinary snapshot reads advance max_ts, and async prewrite
// uses the resulting per-shard lower bound:
//
//	min_commit_ts = max(client_min_commit_ts, start_ts+1, shard.max_ts+1)
//
// A successful async prewrite writes all locks atomically in this engine and
// records the complete secondary key list on the primary lock. Commit may be
// acknowledged before commit records are persisted (CommitOptions.LeaveLocks).
// ResolveLock can then derive the only legal outcome from primary/secondary
// locks and same-start_ts Write records. Protected rollback records prevent a
// delayed prewrite from resurrecting a rolled-back transaction.
package percolator
