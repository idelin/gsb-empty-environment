// Package ikechild implements the deterministic Child SA coordination and
// data-plane anti-replay window used by an IKEv2 (RFC 7296) gateway daemon.
//
// The package is intentionally dependency-free (Go standard library only) and
// is safe for concurrent use: every Coordinator and ESNWindow guards its own
// state with a mutex.
//
// # Components
//
//   - Coordinator maintains the bidirectional SPI map (the SPI chosen by each
//     endpoint for its inbound SA), the Child SA lifecycle, and the
//     simultaneous-rekey arbitration state machine.
//   - TrafficSelector / NarrowSelectors implement the TSi/TSr intersection
//     narrowing performed while negotiating CREATE_CHILD_SA.
//   - ESNWindow implements the RFC 4303 64-bit extended sequence number
//     replay window, including high-bit inference when the wire 32-bit
//     sequence counter wraps at 2^32.
//   - Arbitrate decides a simultaneous REKEY_SA collision by comparing the
//     two rekey initiator nonces lexicographically: the endpoint holding the
//     smaller nonce wins and its newly created SA carries traffic; the loser's
//     new SA is marked StateDeletePending and torn down with DELETE.
//
// The state machine is event driven: every Handle call returns the messages
// the daemon must send, so an external transport (UDP/IKE socket or a test
// bus) owns delivery and ordering. The test suite drives two coordinators
// through deterministic interleavings, including delayed CREATE_CHILD_SA
// responses and DELETE notifications crossing in flight.
package ikechild
