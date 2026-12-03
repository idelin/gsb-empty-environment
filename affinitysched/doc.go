// Package affinitysched implements an affinity-aware scheduler with memory
// backpressure and cross-node work stealing for a distributed stream/batch
// runtime.
//
// The scheduler is a self-contained, deterministic simulation driven by
// logical time. It consumes a DAG of tasks carrying input-shard locality
// hints, memory estimates and upstream dependencies, and dispatches them onto
// memory-capped worker nodes. Only the Go standard library is used.
//
// Core mechanisms:
//   - Ready priority from unfinished-dependency count and weighted input
//     bytes; per-node expected transfer cost from non-cached shards and
//     non-local intermediate outputs.
//   - Soft affinity dispatch (wait a short window or schedule on the nearest
//     available node) combined with hard capability, pinning and memory
//     quota gates.
//   - High-watermark backpressure: a node at or above its high watermark
//     refuses new parent tasks and only runs downstream consumers that
//     release retained intermediate data, depth-first, to break memory
//     deadlocks.
//   - Idle nodes steal unlocked tasks from the tail of overloaded nodes once
//     load-balancing thresholds are crossed.
//   - Spill-to-disk is the last-resort liveness valve when no task can be
//     placed anywhere, so a validated DAG always makes progress.
package affinitysched
