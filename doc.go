// Package qos2 implements the MQTT 5.0 QoS 1/2 session state machines.
//
// The package is deliberately transport-free. Callers feed inbound packets to
// Session.Handle and write the returned outbound packets to the network, or use
// Sender and Receiver independently. It models both halves of one session:
//
//   - Sender: Packet Identifier allocation, the peer's Receive Maximum window,
//     the pending queue, PUBACK/PUBREC/PUBCOMP handling, retransmission after
//     reconnect, and termination on error PUBREC.
//   - Receiver: QoS 1 acknowledgement, QoS 2 exactly-once delivery, identifier
//     latching until PUBREL, duplicate PUBLISH suppression, and cleanup on
//     PUBREL.
//
// # Invariants
//
//  1. The number of outbound QoS 1/2 messages in AwaitingPUBACK,
//     AwaitingPUBREC or AwaitingPUBCOMP never exceeds the peer's Receive
//     Maximum. Further messages remain in FIFO order in the pending queue.
//  2. A PUBREC with a success reason code (< 0x80) moves the message to
//     AwaitingPUBCOMP and emits PUBREL. The Receive Maximum slot remains
//     occupied until PUBCOMP. A PUBREC with an error reason code (>= 0x80)
//     releases the identifier and slot immediately and never emits PUBREL.
//  3. The first QoS 2 PUBLISH for a Packet Identifier is delivered to the
//     upper layer exactly once and latched. Retransmissions of that identifier
//     before PUBREL only re-emit PUBREC. PUBREL emits PUBCOMP and releases the
//     latch.
//  4. Connect(false, receiveMaximum) retransmits, in original send order, a
//     PUBLISH(DUP=1) for every message that has not received PUBREC and a
//     PUBREL for every message that has. Newly queued messages are sent only
//     after those retransmissions. Connect(true, receiveMaximum) clears all old
//     sender and receiver session state, including the pending queue and
//     latched inbound identifiers.
//
// # Persistence
//
// SessionState, SenderState and ReceiverState are exported snapshots. A
// Session can be serialised with MarshalBinary/Save and restored with
// UnmarshalBinary/Load. The JSON representation is versioned by StateVersion.
// A restored session is always disconnected because a network connection is
// not part of persistent session state; call Connect(false, receiveMaximum) to
// perform the required in-order retransmissions before sending new messages.
//
// The package is safe for concurrent use. Packet ordering within one direction
// must be preserved by the underlying ordered transport (as with MQTT over
// TCP); the state machines tolerate duplicates, loss, reconnect and
// out-of-order acknowledgements for different Packet Identifiers.
package qos2
