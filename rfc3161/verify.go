// Package rfc3161 verifies RFC 3161 TimeStampResp tokens under a strict,
// attack-oriented security policy. It uses only the Go standard library.
//
// The verifier performs its own recursive DER canonicality check before any
// structural ASN.1 parsing, then enforces the CMS SignedData bindings, the
// RFC 3161 section 2.3 TSA certificate hard gate (critical EKU containing
// exactly id-kp-timeStamping), full chain validation to a caller-supplied
// trust anchor, and semantic TSTInfo checks including messageImprint,
// nonce, policy, genTime and accuracy binding.
package rfc3161

import (
	"crypto"
	"crypto/x509"
	"encoding/asn1"
	"errors"
	"fmt"
	"math/big"
	"time"
)

// Options configures VerifyTimeStampResponse.
type Options struct {
	// TrustedRoots anchors the TSA certificate chain.
	TrustedRoots *x509.CertPool
	// AllowedPolicies is the TSAPolicyId allowlist matched against TSTInfo.policy.
	AllowedPolicies []asn1.ObjectIdentifier
	// Data is the original archived datum whose digest must match messageImprint.
	Data []byte
	// ExpectedNonce is the request nonce. When non-nil, the response must
	// carry a byte-identical INTEGER nonce; stripping the nonce is rejected.
	ExpectedNonce *big.Int
	// MaxAccuracySeconds bounds TSTInfo.accuracy. Zero disables the limit.
	MaxAccuracySeconds int
	// Now overrides the wall clock used for chain validation; zero uses the
	// system clock. TSTInfo.genTime itself must lie inside the leaf validity.
	Now time.Time
}

// VerifiedTimestamp is the result of a fully validated token.
type VerifiedTimestamp struct {
	GenTime      time.Time
	SerialNumber *big.Int
	Policy       asn1.ObjectIdentifier
	Hash         crypto.Hash
	TSACert      *x509.Certificate
	HasNonce     bool
}

// VerifyTimeStampResponse validates a raw ASN.1 DER TimeStampResp against the
// supplied policy and returns the authenticated timestamp data on success.
func VerifyTimeStampResponse(derBytes []byte, opts Options) (*VerifiedTimestamp, error) {
	// DER canonicality is checked first so malformed input can never reach
	// structural parsing or policy validation regardless of Options state.
	if err := validateDER(derBytes); err != nil {
		return nil, err
	}
	if opts.TrustedRoots == nil {
		return nil, errors.New("rfc3161: Options.TrustedRoots is required")
	}
	if len(opts.AllowedPolicies) == 0 {
		return nil, errors.New("rfc3161: Options.AllowedPolicies must not be empty")
	}
	if opts.Data == nil {
		return nil, errors.New("rfc3161: Options.Data is required")
	}

	var resp timeStampResp
	rest, err := asn1.Unmarshal(derBytes, &resp)
	if err != nil {
		return nil, fmt.Errorf("%w: %v", ErrInvalidDER, err)
	}
	if len(rest) != 0 {
		return nil, fmt.Errorf("%w: trailing bytes after TimeStampResp", ErrInvalidDER)
	}

	// PKIStatusInfo: only granted (0) / grantedWithMods (1) are acceptable.
	if resp.Status.Status != 0 && resp.Status.Status != 1 {
		return nil, fmt.Errorf("%w: status=%d", ErrPKIStatus, resp.Status.Status)
	}

	// timeStampToken is OPTIONAL in the ASN.1 module; distinguish absent
	// from a present-but-empty element.
	if len(resp.TimeStampToken.ContentType) == 0 {
		return nil, ErrMissingToken
	}
	if !resp.TimeStampToken.ContentType.Equal(oidSignedData) {
		return nil, fmt.Errorf("%w: outer contentType %v is not id-signedData", ErrContentType, resp.TimeStampToken.ContentType)
	}

	var sd signedData
	// Content is an EXPLICIT [0] wrapper: RawValue.Bytes holds the inner
	// SignedData DER, while FullBytes still carries the context tag.
	if err := unmarshalStrict(resp.TimeStampToken.Content.Bytes, &sd); err != nil {
		return nil, err
	}
	if !sd.EncapContentInfo.EContentType.Equal(oidTSTInfo) {
		return nil, fmt.Errorf("%w: eContentType %v is not id-ct-TSTInfo", ErrContentType, sd.EncapContentInfo.EContentType)
	}
	if len(sd.EncapContentInfo.EContent) == 0 {
		return nil, fmt.Errorf("%w: TSTInfo eContent missing", ErrTSTInfo)
	}
	tstDER := sd.EncapContentInfo.EContent
	if err := validateDER(tstDER); err != nil {
		return nil, err
	}
	var tst tstInfo
	if err := unmarshalStrict(tstDER, &tst); err != nil {
		return nil, err
	}

	if len(sd.SignerInfos) != 1 {
		return nil, fmt.Errorf("%w: got %d SignerInfo elements, require exactly 1", ErrNoSigner, len(sd.SignerInfos))
	}
	signer := sd.SignerInfos[0]

	// Every digest algorithm appearing in the SignedData must be SHA-2
	// with canonical absent/NULL parameters.
	for _, alg := range sd.DigestAlgorithms {
		if _, err := digestForOID(alg); err != nil {
			return nil, err
		}
	}
	digestHash, err := digestForOID(signer.DigestAlgorithm)
	if err != nil {
		return nil, err
	}

	leaf, intermediates, err := buildCertSets(sd.Certificates)
	if err != nil {
		return nil, err
	}
	if err := matchSignerID(leaf, signer.SID); err != nil {
		return nil, err
	}
	if err := enforceTSAEKUGate(leaf); err != nil {
		return nil, err
	}

	// TSTInfo semantic checks; genTime is also used for chain validation.
	genTime, err := parseGenTime(tst.GenTime)
	if err != nil {
		return nil, err
	}
	if err := checkTSTInfoSemantics(tst, opts); err != nil {
		return nil, err
	}
	if genTime.Before(leaf.NotBefore) || genTime.After(leaf.NotAfter) {
		return nil, fmt.Errorf("%w: genTime %s outside leaf validity [%s, %s]",
			ErrGenTime, genTime.UTC().Format(time.RFC3339),
			leaf.NotBefore.UTC().Format(time.RFC3339), leaf.NotAfter.UTC().Format(time.RFC3339))
	}

	verifyAt := opts.Now
	if verifyAt.IsZero() {
		verifyAt = time.Now()
	}
	if _, err := leaf.Verify(x509.VerifyOptions{
		Roots:         opts.TrustedRoots,
		Intermediates: intermediates,
		CurrentTime:   verifyAt,
		KeyUsages:     []x509.ExtKeyUsage{x509.ExtKeyUsageTimeStamping},
	}); err != nil {
		return nil, fmt.Errorf("%w: chain verification failed: %v", ErrInvalidTSACertificate, err)
	}

	// signedAttrs are mandatory for a timestamp token (RFC 3161 2.4.1).
	if len(signer.SignedAttrs.FullBytes) == 0 {
		return nil, fmt.Errorf("%w: SignerInfo has no signedAttrs", ErrSignedAttrs)
	}
	attrs, err := parseSignedAttrs(signer.SignedAttrs.FullBytes)
	if err != nil {
		return nil, err
	}
	if err := checkContentTypeAttr(attrs, oidTSTInfo); err != nil {
		return nil, err
	}
	if err := checkMessageDigestAttr(attrs, tstDER, digestHash); err != nil {
		return nil, err
	}
	if err := checkESSBinding(attrs, leaf); err != nil {
		return nil, err
	}

	sigHash, err := signatureHashForOID(signer.SignatureAlgorithm)
	if err != nil {
		return nil, err
	}
	signedAttrsDER := canonicalSignedAttrsDER(signer.SignedAttrs.FullBytes)
	if err := verifyTSASignature(leaf, sigHash, signedAttrsDER, signer.Signature); err != nil {
		return nil, err
	}

	return &VerifiedTimestamp{
		GenTime:      genTime,
		SerialNumber: big.NewInt(int64(tst.SerialNumber)),
		Policy:       tst.Policy,
		Hash:         digestHash,
		TSACert:      leaf,
		HasNonce:     len(tst.Nonce.FullBytes) != 0,
	}, nil
}
