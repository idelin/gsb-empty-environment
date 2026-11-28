// Package spanner implements Google-Spanner-style cross-shard transactions
// and lock-free snapshot reads for a distributed database kernel.
//
// The package mirrors Spanner's core concurrency machinery:
//
//   - TrueTime: a Clock exposes an uncertainty interval [Earliest, Latest].
//     The bundled VirtualClock is injectable and fully deterministic, so
//     tests control clock skew explicitly.
//   - MVCC shard storage: every write is committed at a commit timestamp and
//     old versions remain visible to snapshot reads.
//   - Wound-Wait locking: per-shard read/write locks prevent deadlocks.
//     Older transactions wound (abort) younger conflicting holders; younger
//     transactions wait for older ones. Prepared transactions are never
//     wounded.
//   - Safe time: each shard maintains
//     t_safe = min(t_paxos_safe, min_prepared_ts - 1). Snapshot reads at
//     s_read proceed lock-free only once s_read <= t_safe, so a read can
//     never observe a snapshot that a still-prepared transaction might
//     later overwrite.
//   - Two-phase commit: participants record s_prepare > max(s_max,
//     TT.now().Latest); the coordinator picks
//     s_commit >= max(all s_prepare, TT.now().Latest, s_coord_max + 1),
//     then performs Commit Wait until TT.now().Earliest > s_commit before
//     releasing write locks and acknowledging the commit. This is what
//     makes external consistency hold under clock skew.
//   - Recovery: coordinators log prepare/commit decisions to a CoordLog and
//     participants log prepared/committed records to a StableLog, so a
//     crashed coordinator or restarted participant resolves in-doubt
//     transactions with idempotent Commit/Abort replays.
//
// The package has zero external dependencies.
package spanner
