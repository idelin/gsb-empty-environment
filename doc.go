// Package quic implements the QUIC packet loss detection and congestion
// control algorithms from RFC 9002, together with the ECN validation state
// machine from RFC 9000 Section 13.4.2.1.
//
// The package is deliberately free of external dependencies and performs no
// I/O. It owns only the recovery-relevant protocol state:
//
//   - the three independent packet number spaces (Initial, Handshake and
//     Application Data) with their sent-packet tables,
//   - the RTT estimator from RFC 9002 Section 5.3,
//   - hybrid packet/time-threshold loss detection (Section 6.1),
//   - the loss detection and PTO timer (Section 6.2), including exponential
//     PTO backoff, the server anti-amplification carve-out and the rule that
//     Application Data does not arm a PTO before the handshake is confirmed,
//   - persistent congestion detection (Section 7.6),
//   - a simple NewReno-style congestion controller, and
//   - ECN validation (RFC 9000 Section 13.4.2.1).
//
// Callers drive the state machine with explicit timestamps. The package never
// starts timers itself: after every state change the caller consults NextTimer
// and arms a single timer for the returned deadline. When that timer fires the
// caller invokes OnLossDetectionTimeout.
//
// A Recovery value is not safe for concurrent use.
package quic
