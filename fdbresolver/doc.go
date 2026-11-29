// Package fdbresolver provides a zero-dependency, FoundationDB-style
// optimistic concurrency control engine.
//
// A transaction carries a read_version, a set of read conflict ranges and a
// set of write conflict ranges. Every range is a half-open byte interval
// [begin, end). The resolver keeps, for a bounded version window, the highest
// commit version that wrote every byte interval, and allows a transaction to
// commit only when none of its read conflict ranges contains a committed
// write whose commit version is greater than its read version.
//
// The package contains three layers:
//
//   - IntervalHistory: an ordered byte-range map supporting range max-update,
//     range max-query, range splitting/merging and window-based expiration.
//   - Resolver: single-shard ordered batch resolution, including visibility
//     of writes made by earlier transactions inside the same batch.
//   - Coordinator: two-phase resolution over a static set of shards. Phase
//     one only probes and reserves into per-batch scratch state; global
//     history is mutated in phase two and only when every involved shard
//     accepts every involved transaction.
//
// All types in this package are non-concurrent; guard them externally if they
// are shared between goroutines.
package fdbresolver
