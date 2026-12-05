// Package stirshaken implements a strict, standards-based STIR/SHAKEN
// verification package for SIP boundary controllers (SBCs).
//
// It implements the rules of RFC 8224 (Authenticated Identity Management in
// SIP), RFC 8225 (PASSporT) and RFC 8226 (STI certificates, TNAuthList) using
// only the Go standard library. The package covers:
//
//   - parsing of the SIP Identity header (full JWS Compact Serialization and
//     the detached/Compact form with an omitted payload);
//   - strict JWS Protected Header and PASSporT claims validation;
//   - ES256 (ECDSA P-256 + SHA-256) signature verification over the fixed
//     64-byte R||S signature encoding of RFC 7515;
//   - RFC 8224 E.164 number normalization and From/To binding checks;
//   - X.509 chain, validity and EKU checks against caller-injected x5u
//     certificate caches;
//   - ASN.1 decoding of the RFC 8226 TNAuthList extension
//     (OID 1.3.6.1.5.5.7.1.26) and SPC/TNRange/TN scope coverage;
//   - freshness/Date-skew checks, (origid, orig.tn, iat) replay protection
//     and mandatory-"A" number-segment attestation downgrade adjudication.
//
// The package is intentionally side-effect free with respect to networking:
// certificate chains are supplied through a CertSource cache keyed by the
// x5u/info URI.
package stirshaken

import "errors"

// Reject codes are stable machine-readable verdict reasons returned in
// Result.Code. They are safe to use in SBC logs, metrics and Reason headers.
const (
	CodeIdentityMissing      = "identity-missing"
	CodeMalformedIdentity    = "identity-malformed"
	CodeUnsupportedAlgorithm = "alg-unsupported"
	CodeHeaderMismatch       = "header-mismatch"
	CodeInfoDomainUntrusted  = "info-domain-untrusted"
	CodeCertUnavailable      = "cert-unavailable"
	CodeCertChain            = "cert-chain-invalid"
	CodeCertExpired          = "cert-validity"
	CodeEKUNotPermitted      = "eku-not-permitted"
	CodeTNAuthListMissing    = "tnauthlist-missing"
	CodeTNAuthNotAuthorized  = "tnauth-not-authorized"
	CodeBadClaims            = "claims-invalid"
	CodeSignatureInvalid     = "signature-invalid"
	CodeNumberMismatch       = "orig-number-mismatch"
	CodeDestinationGraft     = "destination-graft"
	CodeStaleTimestamp       = "iat-stale"
	CodeDateSkew             = "date-skew"
	CodeReplay               = "replay"
	CodeAttestDowngrade      = "attestation-downgrade"
)

// Sentinel errors allow callers to classify failures with errors.Is.
var (
	ErrIdentityMissing     = errors.New("stirshaken: no Identity header present")
	ErrMalformedIdentity   = errors.New("stirshaken: malformed Identity header")
	ErrUnsupportedAlg      = errors.New("stirshaken: JWS algorithm must be ES256")
	ErrHeaderMismatch      = errors.New("stirshaken: Identity parameters and JWS protected header disagree")
	ErrInfoDomainUntrusted = errors.New("stirshaken: info/x5u URI host is not in the trusted HTTPS domain allowlist")
	ErrCertUnavailable     = errors.New("stirshaken: no certificate chain cached for x5u URI")
	ErrCertChain           = errors.New("stirshaken: certificate chain does not validate to a trusted STI-PA root")
	ErrCertExpired         = errors.New("stirshaken: certificate is outside its validity period")
	ErrEKUNotPermitted     = errors.New("stirshaken: certificate EKU does not permit STIR signing")
	ErrTNAuthListMissing   = errors.New("stirshaken: signing certificate lacks the RFC 8226 TNAuthList extension")
	ErrTNAuthNotAuthorized = errors.New("stirshaken: TNAuthList does not authorize the originating number")
	ErrBadClaims           = errors.New("stirshaken: invalid PASSporT claims")
	ErrSignatureInvalid    = errors.New("stirshaken: ES256 signature verification failed")
	ErrNumberMismatch      = errors.New("stirshaken: SIP From number does not match PASSporT orig.tn")
	ErrDestinationGraft    = errors.New("stirshaken: SIP To number is not covered by PASSporT dest.tn")
	ErrStaleTimestamp      = errors.New("stirshaken: PASSporT iat is outside the freshness window")
	ErrDateSkew            = errors.New("stirshaken: PASSporT iat deviates from the SIP Date header beyond the skew window")
	ErrReplay              = errors.New("stirshaken: duplicate PASSporT delivery detected (replay)")
	ErrAttestDowngrade     = errors.New("stirshaken: attestation level downgrade on a mandatory-A number segment")
)
