// Package homa implements the receiver-driven, grant-based transport layer
// used by low-latency datacenter RPC.  The design follows Homa:
//
//   - A sender may emit an initial unscheduled prefix (bounded by
//     SenderOptions.UnscheduledLimit) without waiting for the receiver.
//     Every data packet declares the total message length and the offset
//     through which the sender will send unscheduled.
//   - All bytes beyond that prefix require GRANT packets from the receiver.
//     Grants are cumulative in this implementation: each grant extends
//     the message's grantedOffset, and a sender never emits scheduled
//     bytes at or beyond that offset.
//   - The receiver keeps every active message's remaining byte count,
//     orders messages by shortest remaining processing time (SRPT), maps
//     that order onto several network priority levels, and hands out
//     incremental grants from a link window controlled by the overcommit
//     factor.
//   - A receiver reclaims grant credit from messages whose sender has gone
//     silent for BusyTimeout.  Unsent grant credit is revoked (the sender's
//     grantedOffset is lowered), the message is suspended, and the freed
//     window is immediately offered to other messages.  A small probe grant
//     periodically restarts a suspended sender so reclaim can never deadlock.
//   - Missing bytes below data the sender has already emitted are repaired
//     with explicit resend requests after ResendTimeout without progress.
//
// The package uses only the Go standard library.  Receiver and Sender are
// safe for concurrent use; all state changes are serialized by a mutex.
package homa
