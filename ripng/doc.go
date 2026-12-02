// Package ripng is a standard-library-only implementation of the RIPng
// IPv6 routing protocol (RFC 2080) consisting of a wire-format codec and
// a routing-table state machine.
//
// # Wire format (packet.go)
//
// Messages use the fixed 4-octet header and a sequence of fixed 20-octet
// route table entries (RTEs). Two RTE kinds are supported:
//
//   - route RTEs carrying an IPv6 prefix, route tag and metric in 1..16,
//     where 16 is the infinity/unreachable marker;
//   - Next-Hop RTEs (metric 0xFF) that switch the next-hop scope of all
//     following route RTEs, until another Next-Hop RTE or the end of the
//     datagram. The all-zeros address (::) resets the scope to the packet
//     originator; non-link-local next hops are rejected and fall back to
//     the originator.
//
// Message.Marshal and Parse perform strict validation, including the
// 1..16 metric check, version/reserved-field checks and the 61-RTE
// minimum-MTU bound. SplitDatagrams fragments larger updates while
// preserving Next-Hop scope across fragments.
//
// # State machine (engine.go, update.go, advertise.go)
//
// Engine implements the Bellman-Ford route decision, per-interface split
// horizon and poison reverse advertisement construction, link-local
// source validation, the 16-hop unreachable marker and debounced
// triggered updates with RFC 2453-style suppression.
//
// RIP-learned routes move through two states:
//
//	StateReachable --(180 s Timeout)--> StateInvalid --(120 s GC)--> deleted
//
// All timing is read from an injectable Clock. RealClock wraps wall time
// for production use; VirtualClock is advanced manually so the timeout and
// garbage-collection transitions are fully deterministic in tests.
package ripng
