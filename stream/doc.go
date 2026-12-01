// Package stream implements a dependency-free operator runtime for stateful
// stream processing on top of a multi-input-channel DAG.
//
// The package provides exactly-once semantics through Chandy-Lamport style
// checkpoint barriers:
//
//   - In Aligned mode a channel blocks once it receives a checkpoint barrier;
//     records and watermarks arriving afterwards are buffered in ingress order
//     until every input channel has reached the same barrier. At that point the
//     local key-value state is snapshotted atomically, the barrier is
//     broadcast downstream and the blocked channels are drained in global
//     arrival order.
//   - In Unaligned mode barriers are broadcast immediately on arrival while
//     post-barrier records are still buffered. The overflow buffers become
//     part of the checkpoint state and are re-injected on recovery, so no
//     source replay is required for in-flight records.
//
// Event-time watermarks are tracked independently per input channel and
// combined into a global watermark equal to the minimum over all non-idle
// channels. Idle source channels are detected through a processing-time
// timeout so that a silent channel cannot stall the global watermark.
// Tumbling event-time windows fire when the global watermark passes their
// end. Late records are either folded into an already fired window as an
// incremental correction (within AllowedLateness) or routed to a side output
// once the window has been purged.
package stream
