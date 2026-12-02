// Package crdt implements conflict-free replicated data types for edge
// state synchronization.
//
// The package provides two state- and delta-based CRDTs:
//
//   - ORSet is an observed-remove set. Every Add creates a globally unique
//     causal dot. Remove only tombstones the dots observed by the remover, so a
//     concurrent Add is never lost.
//   - RGA is a replicated growable array. Concurrent insertions at the same
//     anchor are ordered deterministically by descending Lamport timestamp and
//     then by replica ID.
//
// Both types expose full-state snapshots (State), causal-context deltas
// (Delta), merge operations, and tombstone collection. A tombstone is only
// collectable when every active replica's version vector covers the deletion
// event. Collection leaves a compact retired-dot marker behind; this marker
// prevents a delayed duplicate of an old Add from resurrecting deleted state.
//
// All synchronization operations are join-semilattice merges: they are
// commutative, associative, and idempotent. Duplicate and out-of-order
// delivery is therefore safe.
package crdt
