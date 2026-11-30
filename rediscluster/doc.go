// Package rediscluster is a zero-dependency, in-process implementation of the
// Redis Cluster routing and control-plane semantics, importable as a normal Go
// package.
//
// It covers four cooperating layers:
//
//   - Hash layer: CRC16-CCITT (XMODEM, polynomial 0x1021, initial value 0)
//     mapped onto 16384 slots and the exact "{hash_tag}" extraction rule,
//     including the empty "{}" exception and CROSSSlot multi-key checks.
//   - Node state machine: per-node MIGRATING/IMPORTING slot states with
//     MOVED/ASK/TRYAGAIN/CROSSSLOT admission rules and one-shot ASKING
//     sessions matching the server-side Redis behavior.
//   - Control plane: atomic single-key MigrateKey hand-off, SetSlotNode
//     cut-over that bumps a globally monotonic configEpoch and clears
//     migration state, plus gossip exchange where the strictly higher
//     configEpoch wins so the cluster converges without split-brain owners.
//   - Smart client (Router): permanent MOVED cache refreshes, one-shot ASK
//     retries prefixed by ASKING without cache pollution, bounded TRYAGAIN
//     exponential backoff, and a 16-hop redirection-loop guard.
//
// Only the Go standard library is used.
package rediscluster
