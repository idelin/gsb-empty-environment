// Package ct implements offline Certificate Transparency (RFC 6962)
// verification using only the Go standard library.
//
// The package parses TLS-encoded SignedCertificateTimestampList values,
// reconstructs both x509_entry and precert_entry signed payloads, verifies
// SCT signatures against trusted logs, and enforces a multi-operator log
// policy. It also implements the RFC 6962 Merkle tree hash,
// inclusion-proof, and consistency-proof algorithms with strict domain
// separation and proof-shape checks.
package ct

import (
	"errors"
	"fmt"
)

const (
	// VersionV1 is the RFC 6962 v1 SignedCertificateTimestamp version.
	VersionV1 byte = 0

	// HashSHA256 is the TLS 1.2 HashAlgorithm value for SHA-256.
	HashSHA256 byte = 4

	// SignatureRSA is the TLS 1.2 SignatureAlgorithm value for RSA PKCS#1 v1.5.
	SignatureRSA byte = 1

	// SignatureECDSA is the TLS 1.2 SignatureAlgorithm value for ECDSA.
	SignatureECDSA byte = 3

	// DefaultMinDistinctOperators is the default Certificate Transparency
	// policy minimum: at least two distinct log operators must vouch for a
	// certificate.
	DefaultMinDistinctOperators = 2
)

var (
	// ErrUnsupportedVersion indicates an SCT version this package does not
	// understand.
	ErrUnsupportedVersion = errors.New("ct: unsupported SCT version")

	// ErrMalformedSCT indicates an invalid TLS encoding.
	ErrMalformedSCT = errors.New("ct: malformed SCT")

	// ErrSCTExtensionNotFound indicates that an X.509 certificate does not
	// carry the SCT list extension.
	ErrSCTExtensionNotFound = errors.New("ct: SCT list extension not found")
)

func malformed(format string, args ...any) error {
	return fmt.Errorf("%w: %s", ErrMalformedSCT, fmt.Sprintf(format, args...))
}
