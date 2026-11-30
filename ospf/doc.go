// Package ospf is a zero-dependency, importable Go implementation of the
// OSPFv2 (RFC 2328) link state database and two-phase SPF route calculation.
//
// It is built around a virtual clock so every behavior is deterministic and
// testable without wall-clock time:
//
//   - LSDB (type LSDB) stores Type 1-5 LSAs, applies the RFC 2328 §13.1
//     freshness comparator (CompareLSA), ages LSAs and raises MaxAge flush
//     events while keeping aged LSAs out of SPF.
//   - Topology groups per-area LSDBs (backbone area 0 plus normal/stub areas)
//     and a domain-wide AS-External LSDB.
//   - ComputeRIB runs the RFC 2328 §16 two-phase calculation: per-area
//     Dijkstra over the bidirectionally validated directed graph with full
//     ECMP next-hop inheritance, then inter-area (Type 3) and external
//     (Type 4/5) synthesis including forwarding-address recursion, E1 total
//     metrics and E2 (external, internal) tuple tie-breaking, applying the
//     intra-area > inter-area > external Type-1 > external Type-2 preference.
package ospf
