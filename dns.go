// Package dnssec implements the DNS wire-format and NSEC3 pieces needed by a
// validating recursive resolver.  It has no dependencies outside the Go
// standard library.
//
// The package deliberately keeps parsing and validation separate:
//
//   - DecodeName and ParseMessage turn untrusted wire data into bounded,
//     validated Go values.
//   - NSEC3Hash performs the RFC 5155 section 5 hash.
//   - NewNSEC3Set and Validator validate parameter consistency and negative
//     existence proofs.
//
// NSEC3 owner names are compared as binary SHA-1 digests, never as their
// base32hex presentation.  Interval checks implement the circular ordering
// from RFC 5155, including a one-record ring.
package dnssec

import "errors"

// RR type and class values used by this package.
const (
	TypeA     uint16 = 1
	TypeNS    uint16 = 2
	TypeCNAME uint16 = 5
	TypeSOA   uint16 = 6
	TypeAAAA  uint16 = 28
	TypeDS    uint16 = 43
	TypeRRSIG uint16 = 46
	TypeNSEC3 uint16 = 50

	ClassIN uint16 = 1
)

// DefaultMaxNSEC3Iterations is the default defensive upper bound for the
// RFC 5155 Iterations field.  A value of 2500 matches the long-standing
// operational limit used by several authoritative server implementations.
// Callers that trust a particular policy can set Validator.MaxIterations.
const DefaultMaxNSEC3Iterations uint16 = 2500

// MaxNSEC3Iterations is an alias for DefaultMaxNSEC3Iterations.
const MaxNSEC3Iterations = DefaultMaxNSEC3Iterations

// Errors returned by the package.  Errors carrying additional context wrap
// one of these sentinels, so callers should use errors.Is.
var (
	ErrTruncated                = errors.New("dnssec: truncated data")
	ErrEmptyLabel               = errors.New("dnssec: empty label")
	ErrLabelTooLong             = errors.New("dnssec: label exceeds 63 octets")
	ErrNameTooLong              = errors.New("dnssec: name exceeds 255 octets")
	ErrInvalidEscape            = errors.New("dnssec: invalid name escape")
	ErrInvalidLabelType         = errors.New("dnssec: invalid label type")
	ErrCompressionLoop          = errors.New("dnssec: compression pointer loop")
	ErrCompressionForward       = errors.New("dnssec: forward compression pointer")
	ErrPointerOutOfBounds       = errors.New("dnssec: compression pointer out of bounds")
	ErrMalformedMessage         = errors.New("dnssec: malformed DNS message")
	ErrMalformedRecord          = errors.New("dnssec: malformed resource record")
	ErrInvalidTypeBitmap        = errors.New("dnssec: invalid NSEC3 type bit maps")
	ErrInvalidNSEC3             = errors.New("dnssec: invalid NSEC3 record")
	ErrUnsupportedHashAlgorithm = errors.New("dnssec: unsupported NSEC3 hash algorithm")
	ErrTooManyIterations        = errors.New("dnssec: NSEC3 iteration count exceeds limit")
	ErrMixedNSEC3Parameters     = errors.New("dnssec: mixed NSEC3 parameters")
	ErrNoClosestEncloser        = errors.New("dnssec: no closest encloser proof")
	ErrNoExactNSEC3             = errors.New("dnssec: no exact NSEC3 match")
	ErrExactNameExists          = errors.New("dnssec: name has an exact NSEC3 match")
	ErrNextCloserNotCovered     = errors.New("dnssec: next closer name is not covered")
	ErrWildcardNotCovered       = errors.New("dnssec: wildcard is not covered")
	ErrWildcardNotMatched       = errors.New("dnssec: wildcard does not match")
	ErrTypeNotDenied            = errors.New("dnssec: queried type is present")
	ErrOptOutRequired           = errors.New("dnssec: Opt-Out proof required")
	ErrOptOutForbidden          = errors.New("dnssec: Opt-Out proof is not valid here")
	ErrInvalidDenialKind        = errors.New("dnssec: invalid denial proof kind")
	ErrInvalidBase32Hex         = errors.New("dnssec: invalid extended-hex base32")
)
