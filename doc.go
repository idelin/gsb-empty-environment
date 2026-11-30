// Package tls13 implements the transport-protection primitives needed by a
// zero-dependency TLS 1.3 proxy or edge gateway.
//
// It covers the RFC 8446 key schedule, transcript hashing (including
// HelloRetryRequest message_hash folding), AEAD record protection, a
// role-specific 1-RTT handshake state machine, Finished verification, and
// independent read/write KeyUpdate generations.
//
// Certificate parsing/authentication, Hello extension negotiation, and
// (EC)DHE key agreement are intentionally outside this package. Callers supply
// the negotiated cipher suite, PSK, and shared secret.
package tls13
