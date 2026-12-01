// Package rendezvous implements a dependency-free elastic rendezvous and
// sharded checkpoint recovery coordinator for large-scale distributed
// training orchestration planes.
//
// The coordinator owns a monotonic sequence of rendezvous rounds. A round
// collects Join calls from worker nodes and atomically closes once the
// membership reaches MaxNodes, or once MinNodes has been continuously present
// for the configured JoinTimeout window. Closing assigns dense ranks
// [0, WorldSize-1] using a deterministic rank policy (sorted node IDs by
// default) and publishes an immutable View. Every membership change (initial
// formation, join, graceful leave, eviction or heartbeat failure) opens a new
// round; heartbeats and gradient commits bound to a superseded round are
// rejected with ErrStaleRound, providing generation fencing.
//
// CheckpointManager coordinates asynchronous sharded checkpoints: each global
// step expects one shard acknowledgement per rank carrying a SHA-256
// checksum. latestValidCheckpointStep advances atomically only after every
// required shard is durable and verified. BuildReshardPlan derives a
// deterministic byte-range remapping between the checkpoint layout (old
// WorldSize) and a restarted view (new WorldSize); ExecuteReshard verifies
// every source checksum before slicing, so incomplete or corrupt checkpoints
// are never loaded.
//
// The package uses only the Go standard library and is safe for concurrent
// use.
package rendezvous
