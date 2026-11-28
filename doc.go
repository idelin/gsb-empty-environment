// Package nsec3 implements RFC 5155 NSEC3 hashing, authoritative hash-chain
// construction, RFC 4034 Type Bit Maps, and authenticated denial-of-existence
// validation for NXDOMAIN, NODATA, wildcard answers, and wildcard NODATA.
//
// The package is self-contained: it uses crypto/sha1 from the standard
// library and its own RFC 4648 Base32Hex implementation. It does not validate
// DNSSEC signatures. Callers must authenticate the supplied NSEC3 RRSIGs and
// the RRsets that triggered wildcard synthesis before treating a successful
// proof as secure.
//
// # Hashing
//
// HashName canonicalizes an owner name to lower-case uncompressed wire
// format and computes RFC 5155 IH(salt, x, k):
//
//	X = SHA1(wire || salt)
//	repeat k times: X = SHA1(X || salt)
//
// Every untrusted iteration count is bounded by DefaultMaxIterations unless a
// caller supplies a stricter or explicitly raised limit.
//
// # Zone construction
//
// BuildZone accepts all authoritative RRsets, including empty non-terminals,
// wildcard owners, delegations, and optional DS records. It inserts implied
// empty non-terminals and emits a closed, binary-hash-sorted ring. In Opt-Out
// mode unsigned delegations and empty non-terminals derived only from them are
// omitted.
//
// # Proof validation
//
// NewVerifier or a built Zone validates:
//
//   - NXDOMAIN: exact closest encloser, next-closer cover, and wildcard cover.
//   - NODATA: exact NSEC3 whose bitmap lacks QTYPE and CNAME, or an Opt-Out
//     covering NSEC3 for an unsigned delegation.
//   - Wildcard answer: next-closer nonexistence; a supplied wildcard NSEC3
//     bitmap is checked additionally.
//   - Wildcard NODATA: next-closer nonexistence and a wildcard bitmap lacking
//     QTYPE and CNAME.
//
// The verifier also exposes VerifyWildcardExpansion for validators that
// authenticate the wildcard RRset separately from its RRSIG.
package nsec3
