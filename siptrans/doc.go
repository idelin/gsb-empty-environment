// Package siptrans implements the SIP transaction layer of RFC 3261
// (Section 17) with the RFC 6026 updates, as a zero-dependency,
// importable state machine package.
//
// It provides the four transaction state machines:
//
//   - InviteClientTx    RFC 3261 17.1.1 + RFC 6026 Accepted (Timer M)
//   - NonInviteClientTx RFC 3261 17.1.2
//   - InviteServerTx    RFC 3261 17.2.1 + RFC 6026 Accepted (Timer L)
//   - NonInviteServerTx RFC 3261 17.2.2
//
// All thirteen timers (A through K of RFC 3261, L and M of RFC 6026)
// are driven by a single deterministic virtual Clock, so the full
// retransmission and absorption behaviour is testable without real
// sleeps. Unreliable transports (UDP) arm the retransmission timers
// A, E and G; reliable transports (TCP/TLS/...) disable them and
// collapse the absorption timers D, I and K to zero.
//
// Message routing follows the matching rules of RFC 3261 Section
// 17.1.3: the top Via branch parameter must carry the z9hG4bK magic
// cookie and, together with the Via sent-by and the CSeq method, forms
// the transaction key. An ACK only ever matches an INVITE server
// transaction in the Completed state (the ACK to a non-2xx final
// response); the end-to-end ACK to a 2xx carries a fresh branch and is
// handed to the transaction user without a transaction.
package siptrans
