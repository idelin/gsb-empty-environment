package dane

import (
	"crypto/sha256"
	"crypto/sha512"
	"crypto/subtle"
	"crypto/x509"
	"errors"
	"fmt"
)

// Usage is the TLSA Certificate Usage field (RFC 6698, Section 2.1.1).
type Usage uint8

const (
	// UsagePKIXTA (0) is a PKIX trust-anchor constraint: the chain must
	// pass PKIX validation and the association matches a CA element of the
	// validated path.
	UsagePKIXTA Usage = 0
	// UsagePKIXEE (1) is a PKIX end-entity constraint: the presented leaf
	// must pass PKIX validation and the association matches the leaf.
	UsagePKIXEE Usage = 1
	// UsageDANETA (2) is a DANE trust anchor: the association matches a CA
	// that anchors the presented chain. No Web-PKI trust is required.
	UsageDANETA Usage = 2
	// UsageDANEEE (3) is a DANE end-entity binding: the association matches
	// the presented leaf directly. No PKIX path validation is required.
	UsageDANEEE Usage = 3
)

// String returns the RFC 6698 mnemonic for the usage value.
func (u Usage) String() string {
	switch u {
	case UsagePKIXTA:
		return "PKIX-TA(0)"
	case UsagePKIXEE:
		return "PKIX-EE(1)"
	case UsageDANETA:
		return "DANE-TA(2)"
	case UsageDANEEE:
		return "DANE-EE(3)"
	default:
		return fmt.Sprintf("Usage(%d)", uint8(u))
	}
}

// Selector is the TLSA Selector field (RFC 6698, Section 2.1.2).
type Selector uint8

const (
	// SelectorCertificate (0) selects the full DER-encoded certificate.
	SelectorCertificate Selector = 0
	// SelectorSPKI (1) selects the DER-encoded SubjectPublicKeyInfo.
	SelectorSPKI Selector = 1
)

// String returns the RFC 6698 mnemonic for the selector value.
func (s Selector) String() string {
	switch s {
	case SelectorCertificate:
		return "Cert(0)"
	case SelectorSPKI:
		return "SPKI(1)"
	default:
		return fmt.Sprintf("Selector(%d)", uint8(s))
	}
}

// MatchingType is the TLSA Matching Type field (RFC 6698, Section 2.1.3).
type MatchingType uint8

const (
	// MatchingExact (0) carries the exact selected bytes.
	MatchingExact MatchingType = 0
	// MatchingSHA256 (1) carries the SHA-256 digest of the selected bytes
	// (32 octets).
	MatchingSHA256 MatchingType = 1
	// MatchingSHA512 (2) carries the SHA-512 digest of the selected bytes
	// (64 octets).
	MatchingSHA512 MatchingType = 2
)

// String returns the RFC 6698 mnemonic for the matching type value.
func (m MatchingType) String() string {
	switch m {
	case MatchingExact:
		return "Exact(0)"
	case MatchingSHA256:
		return "SHA2-256(1)"
	case MatchingSHA512:
		return "SHA2-512(2)"
	default:
		return fmt.Sprintf("MatchingType(%d)", uint8(m))
	}
}

// ErrInvalidTLSA indicates a TLSA record with unsupported field values or
// an association whose length does not match its matching type.
var ErrInvalidTLSA = errors.New("dane: invalid TLSA record")

// TLSA is a decoded TLSA resource record (RFC 6698, Section 2.1).
type TLSA struct {
	Usage        Usage
	Selector     Selector
	MatchingType MatchingType
	// Association is the raw association payload: the exact selected bytes
	// for MatchingExact, or the digest bytes for MatchingSHA256/MatchingSHA512.
	Association []byte
}

// Valid reports whether the record is usable by this implementation: all
// three fields use assigned values and the association length is consistent
// with the matching type. Records with reserved or private-use field values
// are not usable and are skipped during verification (RFC 6698 Section 4.1).
func (r TLSA) Valid() bool {
	if r.Usage > UsageDANEEE || r.Selector > SelectorSPKI {
		return false
	}
	switch r.MatchingType {
	case MatchingExact:
		return len(r.Association) > 0
	case MatchingSHA256:
		return len(r.Association) == sha256.Size
	case MatchingSHA512:
		return len(r.Association) == sha512.Size
	default:
		return false
	}
}

// Validate returns an error wrapping ErrInvalidTLSA when the record is not
// usable.
func (r TLSA) Validate() error {
	if r.Usage > UsageDANEEE {
		return fmt.Errorf("%w: unsupported certificate usage %d", ErrInvalidTLSA, uint8(r.Usage))
	}
	if r.Selector > SelectorSPKI {
		return fmt.Errorf("%w: unsupported selector %d", ErrInvalidTLSA, uint8(r.Selector))
	}
	switch r.MatchingType {
	case MatchingExact:
		if len(r.Association) == 0 {
			return fmt.Errorf("%w: empty exact association", ErrInvalidTLSA)
		}
	case MatchingSHA256:
		if len(r.Association) != sha256.Size {
			return fmt.Errorf("%w: SHA-256 association must be %d bytes, got %d",
				ErrInvalidTLSA, sha256.Size, len(r.Association))
		}
	case MatchingSHA512:
		if len(r.Association) != sha512.Size {
			return fmt.Errorf("%w: SHA-512 association must be %d bytes, got %d",
				ErrInvalidTLSA, sha512.Size, len(r.Association))
		}
	default:
		return fmt.Errorf("%w: unsupported matching type %d", ErrInvalidTLSA, uint8(r.MatchingType))
	}
	return nil
}

func (r TLSA) String() string {
	return fmt.Sprintf("TLSA{Usage:%s Selector:%s Matching:%s AssociationLen:%d}",
		r.Usage, r.Selector, r.MatchingType, len(r.Association))
}

// RecordSet is the decoded TLSA RRset for one TLS owner name together with
// its DNSSEC validation state.
//
// DNSSECSecure must be true only when the complete TLSA RRset passed DNSSEC
// validation (RFC 4033-4035): either the caller validated the RRSIG/DS chain
// itself, or the records were returned by a DNSSEC-validating resolver with
// the AD bit set (see DNSResolver). Verify and Authenticate refuse to use
// records from a RecordSet with DNSSECSecure == false.
type RecordSet struct {
	// Owner is the TLSA owner name, e.g. "_443._tcp.mail.example.com".
	Owner string
	// Records are the TLSA RRs in the RRset.
	Records []TLSA
	// DNSSECSecure reports successful DNSSEC validation of the RRset.
	DNSSECSecure bool
	// Truncated is set when a UDP response had the TC bit set; the bundled
	// DNSResolver retries such lookups over TCP.
	Truncated bool
	// RCode is the DNS response code of the lookup (0 = NOERROR, 3 = NXDOMAIN).
	RCode uint16
}

// UsableRecords returns the records that pass TLSA.Valid.
func (rs *RecordSet) UsableRecords() []TLSA {
	if rs == nil {
		return nil
	}
	usable := make([]TLSA, 0, len(rs.Records))
	for _, record := range rs.Records {
		if record.Valid() {
			usable = append(usable, record)
		}
	}
	return usable
}

// AssociationFor computes the TLSA association payload for certificate using
// the given selector and matching type. It is useful for provisioning
// records and for tests.
func AssociationFor(certificate *x509.Certificate, selector Selector, matching MatchingType) ([]byte, error) {
	selected, err := selectedCertificateBytes(certificate, selector)
	if err != nil {
		return nil, err
	}
	switch matching {
	case MatchingExact:
		return append([]byte(nil), selected...), nil
	case MatchingSHA256:
		sum := sha256.Sum256(selected)
		return sum[:], nil
	case MatchingSHA512:
		sum := sha512.Sum512(selected)
		return sum[:], nil
	default:
		return nil, fmt.Errorf("%w: unsupported matching type %d", ErrInvalidTLSA, uint8(matching))
	}
}

func selectedCertificateBytes(certificate *x509.Certificate, selector Selector) ([]byte, error) {
	if certificate == nil {
		return nil, errors.New("dane: nil certificate")
	}
	switch selector {
	case SelectorCertificate:
		if len(certificate.Raw) == 0 {
			return nil, errors.New("dane: certificate has no DER encoding")
		}
		return certificate.Raw, nil
	case SelectorSPKI:
		if len(certificate.RawSubjectPublicKeyInfo) == 0 {
			return nil, errors.New("dane: certificate has no SubjectPublicKeyInfo")
		}
		return certificate.RawSubjectPublicKeyInfo, nil
	default:
		return nil, fmt.Errorf("%w: unsupported selector %d", ErrInvalidTLSA, uint8(selector))
	}
}

// matchesCertificate reports whether the record's association matches the
// selector-selected bytes of certificate under the record's matching type.
// Comparison is constant-time.
func (r TLSA) matchesCertificate(certificate *x509.Certificate) (bool, error) {
	selected, err := selectedCertificateBytes(certificate, r.Selector)
	if err != nil {
		return false, err
	}
	return r.matchesBytes(selected), nil
}

func (r TLSA) matchesBytes(selected []byte) bool {
	switch r.MatchingType {
	case MatchingExact:
		return subtle.ConstantTimeCompare(r.Association, selected) == 1
	case MatchingSHA256:
		sum := sha256.Sum256(selected)
		return subtle.ConstantTimeCompare(r.Association, sum[:]) == 1
	case MatchingSHA512:
		sum := sha512.Sum512(selected)
		return subtle.ConstantTimeCompare(r.Association, sum[:]) == 1
	default:
		return false
	}
}
