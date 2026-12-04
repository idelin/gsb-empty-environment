// Package ice implements the RFC 8445 candidate-pair and connectivity-check
// state machine for an embeddable P2P transport engine.
//
// The package covers canonical candidate and 64-bit pair priorities,
// duplicate candidate removal, Foundation freeze/unfreeze propagation, the
// five candidate-pair states, a high-priority Triggered Check Queue, minimal
// STUN Binding encoding/decoding, Peer-Reflexive learning, Tie-Breaker role
// conflict resolution with 487 Role Conflict, and regular/aggressive
// nomination convergence.
//
// Engine is transport agnostic. Outbound STUN packets are delivered through
// PacketSink; the embedding transport supplies inbound Packet values to
// Engine.HandlePacket or Engine.Receive. The package depends only on the Go
// standard library.
package ice
