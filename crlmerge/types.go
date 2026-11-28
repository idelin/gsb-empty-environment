package crlmerge

import (
	"crypto/x509"
	"encoding/asn1"
	"errors"
	"math/big"
	"time"
)

// Well-known extension and algorithm OIDs used by this package.
var (
	oidCRLNumber                = asn1.ObjectIdentifier{2, 5, 29, 20}
	oidCRLReason                = asn1.ObjectIdentifier{2, 5, 29, 21}
	oidDeltaCRLIndicator        = asn1.ObjectIdentifier{2, 5, 29, 27}
	oidIssuingDistributionPoint = asn1.ObjectIdentifier{2, 5, 29, 28}
	oidCRLDistributionPoints    = asn1.ObjectIdentifier{2, 5, 29, 31}
	oidAuthorityKeyIdentifier   = asn1.ObjectIdentifier{2, 5, 29, 35}
	oidSHA256WithRSA            = asn1.ObjectIdentifier{1, 2, 840, 113549, 1, 1, 11}
	oidSHA384WithRSA            = asn1.ObjectIdentifier{1, 2, 840, 113549, 1, 1, 12}
	oidSHA512WithRSA            = asn1.ObjectIdentifier{1, 2, 840, 113549, 1, 1, 13}
	oidECDSAWithSHA256          = asn1.ObjectIdentifier{1, 2, 840, 10045, 4, 3, 2}
	oidECDSAWithSHA384          = asn1.ObjectIdentifier{1, 2, 840, 10045, 4, 3, 3}
	oidECDSAWithSHA512          = asn1.ObjectIdentifier{1, 2, 840, 10045, 4, 3, 4}
)

// Sentinel errors. Concrete failures are wrapped with these errors so callers
// can use errors.Is to classify the rejection reason.
var (
	ErrMalformedCRL             = errors.New("crlmerge: malformed CRL")
	ErrUnsupportedVersion       = errors.New("crlmerge: unsupported CRL version (only X.509 v2, version == 1)")
	ErrUnknownCriticalExtension = errors.New("crlmerge: unknown critical extension")
	ErrMissingNextUpdate        = errors.New("crlmerge: nextUpdate is required but absent")
	ErrExpiredCRL               = errors.New("crlmerge: CRL is expired or frozen (now >= nextUpdate)")
	ErrNotYetValid              = errors.New("crlmerge: CRL thisUpdate is in the future")
	ErrInvalidSignature         = errors.New("crlmerge: CRL signature verification failed")
	ErrUnsupportedAlgorithm     = errors.New("crlmerge: unsupported CRL signature algorithm")
	ErrIssuerKeyUsage           = errors.New("crlmerge: issuer certificate lacks cRLSign key usage")
	ErrIssuerMismatch           = errors.New("crlmerge: CRL issuer does not match issuer certificate")
	ErrAKIMismatch              = errors.New("crlmerge: authority key identifier mismatch")
	ErrNotDeltaCRL              = errors.New("crlmerge: expected a Delta CRL")
	ErrNotBaseCRL               = errors.New("crlmerge: expected a Base CRL")
	ErrIDPMismatch              = errors.New("crlmerge: issuing distribution point scope mismatch")
	ErrBaseNumberMismatch       = errors.New("crlmerge: Base.cRLNumber is smaller than Delta.baseCRLNumber")
	ErrNumberRollback           = errors.New("crlmerge: Delta.cRLNumber must be greater than Base.cRLNumber")
	ErrScopeMismatch            = errors.New("crlmerge: certificate is outside the CRL issuing distribution point scope")
	ErrIDPNameMismatch          = errors.New("crlmerge: certificate CRL distribution point does not reference this CRL")
	ErrIndirectNotAuthorized    = errors.New("crlmerge: indirect CRL is not authorized by the certificate distribution point")
	ErrReasonsNotCovered        = errors.New("crlmerge: CRL onlySomeReasons does not cover all required revocation reasons")
)

// ReasonCode is the RFC 5280 reasonCode enumerated value of a CRL entry.
type ReasonCode int

const (
	ReasonUnspecified          ReasonCode = 0
	ReasonKeyCompromise        ReasonCode = 1
	ReasonCACompromise         ReasonCode = 2
	ReasonAffiliationChanged   ReasonCode = 3
	ReasonSuperseded           ReasonCode = 4
	ReasonCessationOfOperation ReasonCode = 5
	ReasonCertificateHold      ReasonCode = 6
	ReasonRemoveFromCRL        ReasonCode = 8
	ReasonPrivilegeWithdrawn   ReasonCode = 9
	ReasonAACompromise         ReasonCode = 10
)

// IsPermanent reports whether the reason represents an irreversible
// revocation. certificateHold (6) is temporary; removeFromCRL (8) is a delta
// transition instruction rather than a revocation state.
func (r ReasonCode) IsPermanent() bool {
	switch r {
	case ReasonUnspecified,
		ReasonKeyCompromise,
		ReasonCACompromise,
		ReasonAffiliationChanged,
		ReasonSuperseded,
		ReasonCessationOfOperation,
		ReasonPrivilegeWithdrawn,
		ReasonAACompromise:
		return true
	default:
		return false
	}
}

// ReasonSet is a bit set of RFC 5280 reason codes. Bit i corresponds to
// reasonCode i, matching the DER BIT STRING convention used by
// onlySomeReasons and the CRL distribution points reason field.
type ReasonSet uint16

const allReasonBits ReasonSet = 0x01FE // reasons 1..8 per RFC 5280

// AllReasons returns the set of every reason code that a full-scope CRL is
// expected to cover (reason codes 1 through 8).
func AllReasons() ReasonSet { return allReasonBits }

// Contains reports whether reason r is part of the set.
func (s ReasonSet) Contains(r ReasonCode) bool {
	return r >= 0 && s&(1<<uint(r)) != 0
}

// Empty reports whether no reason bit is set.
func (s ReasonSet) Empty() bool { return s == 0 }

// RevokedEntry is a single merged CRL revocation entry.
type RevokedEntry struct {
	SerialNumber   *big.Int
	RevocationDate time.Time
	Reason         ReasonCode
}

// DistributionPointName mirrors the RFC 5280 DistributionPointName choice.
type DistributionPointName struct {
	FullName     []asn1.RawValue
	RelativeName asn1.RawValue
}

// IDP is the parsed issuingDistributionPoint extension (2.5.29.28).
type IDP struct {
	rawValue                   []byte
	DistributionPoint          *DistributionPointName
	OnlyContainsUserCerts      bool
	OnlyContainsCACerts        bool
	OnlyContainsAttributeCerts bool
	IndirectCRL                bool
	OnlySomeReasons            ReasonSet
	hasOnlySomeReasons         bool
}

// AKI is the parsed authorityKeyIdentifier extension (2.5.29.35).
type AKI struct {
	rawValue      []byte
	KeyIdentifier []byte
}

// CRL is a fully parsed and validated X.509 v2 CRL.
type CRL struct {
	// Raw is the complete DER CertificateList.
	Raw []byte
	// RawTBS is the DER TBSCertList whose bytes are signed.
	RawTBS []byte

	IsDelta       bool
	CRLNumber     *big.Int
	BaseCRLNumber *big.Int // non-nil only when IsDelta is true

	ThisUpdate time.Time
	NextUpdate time.Time
	Issuer     asn1.RawValue

	IDP *IDP
	AKI *AKI

	Entries []RevokedEntry

	signatureAlgorithm algorithmIdentifier
	signature          []byte
}

// UnrevocationViolation records an illegal removeFromCRL attempt discovered
// while applying a Delta CRL. The merged result keeps the certificate
// revoked.
type UnrevocationViolation struct {
	SerialNumber        *big.Int
	BaseReason          ReasonCode
	DeltaRevocationDate time.Time
	Detail              string
}

// MergedCRL is the result of merging a verified Base CRL with a verified
// Delta CRL according to RFC 5280 section 5.2.4.
type MergedCRL struct {
	Base       *CRL
	Delta      *CRL
	entries    map[string]*RevokedEntry
	Violations []UnrevocationViolation
}

// CertState classifies the status of a queried certificate.
type CertState int

const (
	// StateGood means the serial is absent from the merged CRL.
	StateGood CertState = iota
	// StateHold means the certificate is temporarily suspended (reason 6).
	StateHold
	// StateRevoked means the certificate carries a permanent revocation reason.
	StateRevoked
)

// CertificateStatus is the scope-checked answer for a queried certificate.
type CertificateStatus struct {
	State  CertState
	Entry  *RevokedEntry
	Reason ReasonCode
}

// ASN.1 wire structures.

type algorithmIdentifier struct {
	Algorithm  asn1.ObjectIdentifier
	Parameters asn1.RawValue `asn1:"optional"`
}

type extension struct {
	Id       asn1.ObjectIdentifier
	Critical bool `asn1:"optional"`
	Value    []byte
}

type revokedCertASN1 struct {
	SerialNumber   *big.Int
	RevocationDate time.Time
	Extensions     []extension `asn1:"optional"`
}

type tbsCertList struct {
	Raw                 asn1.RawContent
	Version             int `asn1:"optional,default:0"`
	Signature           algorithmIdentifier
	Issuer              asn1.RawValue
	ThisUpdate          time.Time
	NextUpdate          time.Time         `asn1:"optional"`
	RevokedCertificates []revokedCertASN1 `asn1:"optional"`
	Extensions          []extension       `asn1:"tag:0,optional,explicit"`
}

type certificateList struct {
	TBSCertList        tbsCertList
	SignatureAlgorithm algorithmIdentifier
	SignatureValue     asn1.BitString
}

type issuingDistributionPointASN1 struct {
	DistributionPoint          asn1.RawValue  `asn1:"optional,tag:0"`
	OnlyContainsUserCerts      bool           `asn1:"optional,tag:1"`
	OnlyContainsCACerts        bool           `asn1:"optional,tag:2"`
	OnlySomeReasons            asn1.BitString `asn1:"optional,tag:3"`
	IndirectCRL                bool           `asn1:"optional,tag:4"`
	OnlyContainsAttributeCerts bool           `asn1:"optional,tag:5"`
}

type authorityKeyIdentifierASN1 struct {
	KeyIdentifier []byte `asn1:"optional,tag:0"`
}

type distributionPointASN1 struct {
	DistributionPoint asn1.RawValue   `asn1:"optional,tag:0"`
	Reason            asn1.BitString  `asn1:"optional,tag:1"`
	CRLIssuer         []asn1.RawValue `asn1:"optional,explicit,tag:2"`
}

// IssuerCertificate narrows the x509 surface this package relies on. It is
// satisfied by *crypto/x509.Certificate.
type IssuerCertificate = x509.Certificate
