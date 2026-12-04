// Package stream is an embeddable, in-memory re-implementation of the Redis
// Streams data model using only the Go standard library.
//
// The two main entry points are:
//
//   - Engine: a concurrency-safe registry of named streams, suitable for
//     embedding inside an in-memory data service;
//   - Stream: a single stream, usable on its own when no key registry is
//     needed.
//
// The implementation covers the monotonic "<ms>-<seq>" ID rules (including
// clock-rollback protection for automatic IDs), MAXLEN/MINID trimming with
// entriesAdded and maxDeletedEntryID bookkeeping, consumer groups with
// group-global and per-consumer Pending Entries Lists, the two XREADGROUP
// read paths (">" new deliveries versus explicit-ID PEL replay), XACK,
// XCLAIM/XAUTOCLAIM ownership transfer with idle timers and delivery
// counters, and lazy purging of ghost PEL entries whose stream entries were
// removed by XDEL/XTRIM.
//
// All time accounting uses unix-millisecond timestamps. A custom clock can be
// injected through NewStreamWithClock / NewEngineWithClock for deterministic
// testing, including simulated clock rollback.
package stream
