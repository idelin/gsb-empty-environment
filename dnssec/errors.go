package dnssec

import "errors"

var (
	// ErrMalformedMessage indicates that a DNS wire message violates bounds or structure.
	ErrMalformedMessage = errors.New("dnssec: malformed DNS wire message")
	// ErrTruncated indicates that a declared field extends past the message.
	ErrTruncated = errors.New("dnssec: truncated DNS wire field")
	// ErrCompressionLoop indicates a compression pointer cycle or self-reference.
	ErrCompressionLoop = errors.New("dnssec: DNS compression pointer loop")
	// ErrPointerForward indicates that a compression pointer targets the current or later bytes.
	ErrPointerForward = errors.New("dnssec: DNS compression pointer forward jump")
	// ErrNameTooLong indicates an expanded domain name exceeds 255 wire octets.
	ErrNameTooLong = errors.New("dnssec: expanded domain name exceeds 255 octets")
	// ErrInvalidName indicates an invalid DNS name encoding.
	ErrInvalidName = errors.New("dnssec: invalid DNS name")
	// ErrUnsupportedAlgorithm indicates an algorithm is understood neither by policy nor implementation.
	ErrUnsupportedAlgorithm = errors.New("dnssec: unsupported DNSSEC algorithm")
	// ErrWeakAlgorithm indicates a deprecated or policy-disabled DNSSEC algorithm.
	ErrWeakAlgorithm = errors.New("dnssec: weak or deprecated DNSSEC algorithm")
	// ErrBadSignature indicates cryptographic signature verification failed.
	ErrBadSignature = errors.New("dnssec: DNSSEC signature verification failed")
	// ErrKeyMismatch indicates that an RRSIG, DNSKEY, or DS does not match.
	ErrKeyMismatch = errors.New("dnssec: DNSSEC key or key tag mismatch")
	// ErrTrustAnchor indicates that no configured DS anchor authenticates a DNSKEY.
	ErrTrustAnchor = errors.New("dnssec: no trusted DS anchor matches DNSKEY")
	// ErrInvalidTime indicates an RRSIG validity interval check failed under RFC 1982 arithmetic.
	ErrInvalidTime = errors.New("dnssec: RRSIG validity period is not active")
	// ErrLabels indicates an RRSIG Labels/wildcard reconstruction mismatch.
	ErrLabels = errors.New("dnssec: invalid RRSIG Labels or wildcard reconstruction")
	// ErrTTL indicates an RRSIG Original TTL check failed.
	ErrTTL = errors.New("dnssec: RRSIG Original TTL mismatch")
	// ErrNSEC3 indicates a malformed or inconsistent NSEC3 record.
	ErrNSEC3 = errors.New("dnssec: invalid NSEC3 proof")
	// ErrNSEC3Iterations indicates that NSEC3 iterations exceed the configured safety limit.
	ErrNSEC3Iterations = errors.New("dnssec: NSEC3 iteration count exceeds safety limit")
	// ErrNoClosestEncloser indicates that no authenticated NSEC3 owner matches an ancestor.
	ErrNoClosestEncloser = errors.New("dnssec: missing NSEC3 closest encloser proof")
	// ErrNextCloserNotCovered indicates that no NSEC3 interval covers the next closer name.
	ErrNextCloserNotCovered = errors.New("dnssec: next closer name is not covered by NSEC3")
	// ErrWildcardNotCovered indicates that the closest-encloser wildcard is not covered.
	ErrWildcardNotCovered = errors.New("dnssec: wildcard name is not covered by NSEC3")
	// ErrTypeExists indicates that an NSEC3 bitmap proves the queried type exists.
	ErrTypeExists = errors.New("dnssec: NSEC3 type bitmap contains queried type")
	// ErrCNAMEExists indicates that the exact NSEC3 owner has a CNAME RRset.
	ErrCNAMEExists = errors.New("dnssec: NSEC3 type bitmap contains CNAME")
	// ErrNoMatchingNSEC3 indicates that no NSEC3 owner hash matches the QNAME.
	ErrNoMatchingNSEC3 = errors.New("dnssec: no matching NSEC3 record")
	// ErrVerification indicates a generic DNSSEC validation failure.
	ErrVerification = errors.New("dnssec: DNSSEC response verification failed")
)
