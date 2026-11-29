// Package cassandra is a zero-external-dependency, in-process simulation of
// Apache Cassandra style multi-datacenter coordination.
//
// It models the four coordination mechanisms that are most likely to produce
// phantom reads or resurrected deleted data:
//
//   - column-level Last-Write-Wins merging with the deterministic
//     (timestamp, isTombstone, value) tie-break, including tombstones;
//   - the five tunable consistency levels ONE, QUORUM, LOCAL_QUORUM,
//     EACH_QUORUM and ALL with strict per-datacenter quorum accounting;
//   - monotonic blocking read repair (CASSANDRA-10726): digest reads,
//     conflict detection, full-data merge and a minimal diff mutation that
//     blocks for the read consistency level before the client gets a result;
//   - hinted handoff with max_hint_window pruning, per-target byte quotas,
//     gc_grace_seconds expiry skipping and idempotent LWW replay;
//   - speculative (hedged) reads that never count the same replica twice.
//
// The package only depends on the Go standard library and is safe for
// concurrent use.
package cassandra
