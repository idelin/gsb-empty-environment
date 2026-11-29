// Package quicsec implements a zero-dependency, importable collection of
// QUIC v1 (RFC 9000) packet header parsing and gateway-side security
// primitives for an edge transport security-offload data plane.
//
// The package only relies on the Go standard library and provides:
//
//   - 62-bit variable-length integer decoding/encoding (RFC 9000 section 16)
//   - strict long/short header parsing with fixed-bit, connection-ID,
//     truncation and Initial >= 1200 byte datagram enforcement
//     (RFC 9000 sections 17 and 14.1)
//   - authenticated address-validation tokens bound to client IP, original
//     destination connection ID and expiry (HMAC-SHA256)
//   - a hard 3x anti-amplification byte budget for unvalidated peers
//     (RFC 9000 section 8.1.4)
//   - Version Negotiation parsing and downgrade protection cross-checked
//     against the version_information transport parameter
//     (RFC 9000 section 6, RFC 9368, RFC 9369)
//   - concurrency-safe connection and per-peer limiter registries
package quicsec
