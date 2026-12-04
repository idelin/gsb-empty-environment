// Package est implements protocol validation and channel-binding checks for
// the core registration endpoints of RFC 7030 (Enrollment over Secure
// Transport, EST), using only the Go standard library.
//
// The package covers:
//
//   - DER encoding and parsing of the CsrAttrs sequence served by /csrattrs,
//     distinguishing bare OID requests from Attribute structures.
//   - Parsing of PKCS #10 CSRs submitted to /simpleenroll and /simplereenroll
//     in raw DER or Base64 transport encoding.
//   - Extraction of the challengePassword attribute and constant-time
//     comparison against the tls-unique channel binding of the underlying
//     TLS session, implementing the proof-of-possession binding that blocks
//     man-in-the-middle forwarding.
//   - Reenrollment authorization against the client's current mTLS
//     certificate: Subject equality, SubjectAltName containment, channel
//     binding presence, and weak-signature/downgrade rejection.
package est
