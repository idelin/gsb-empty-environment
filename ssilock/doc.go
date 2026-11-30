// Package ssilock implements a zero-dependency, PostgreSQL-style Serializable
// Snapshot Isolation (SSI) predicate-lock engine.
//
// The engine provides the four mechanisms required by an in-memory SSI
// implementation that must scale to millions of rows:
//
//   - Three-level SIREAD predicate locks (Tuple -> Page -> Relation) with
//     automatic, atomic threshold escalation and exact-cover semantics.
//   - Full ancestor-chain (Tuple -> Page -> Relation) rw-antidependency
//     probing on every write, so escalated coarser locks never mask a
//     conflict.
//   - Delayed predicate-lock recycling driven by the SxactGlobalXmin
//     watermark: locks of committed transactions survive until every
//     transaction that was concurrent with them has finished, which is what
//     makes T1 -rw-> T2 -rw-> T3 danger detection possible across commit
//     boundaries.
//   - READ ONLY DEFERRABLE safe-snapshot acquisition: the read-only
//     transaction blocks until no read-write transaction that could become a
//     pivot is active, then runs with zero SIREAD allocations and is provably
//     immune to serialization aborts.
//
// All engine state is guarded by a single mutex, and condition-variable waits
// always re-check their predicate, so the engine is deadlock free and safe
// for concurrent use under the Go race detector.
package ssilock
