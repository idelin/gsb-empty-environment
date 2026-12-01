package ocspverify

import (
	"crypto/subtle"
	"crypto/x509"
	"fmt"
	"time"
)

// SignerKind identifies which trusted key verified the OCSP signature.
type SignerKind int

const (
	SignerUnknown SignerKind = iota
	SignerCA
	SignerDelegatedResponder
)

// Policy controls verification time, freshness and hash policy.
type Policy struct {
	// Now is the verification instant. Zero means time.Now at verification.
	Now time.Time
	// ClockSkew permits small future/past clock differences. Zero defaults to
	// five minutes.
	ClockSkew time.Duration
	// MaxFreshness is the maximum allowed nextUpdate-thisUpdate span. Zero
	// defaults to seven days.
	MaxFreshness time.Duration
	// AllowSHA1 permits SHA-1 CertID hashes. SHA-1 is disabled by default.
	AllowSHA1 bool
	// ExpectedNonce is the Nonce from the OCSP request. When non-empty, the
	// response must contain an equal id-pkix-ocsp-nonce extension.
	ExpectedNonce []byte
}

// DefaultPolicy returns a policy with deterministic-free operational defaults.
func DefaultPolicy() Policy {
	return Policy{
		Now:          time.Now(),
		ClockSkew:    5 * time.Minute,
		MaxFreshness: 7 * 24 * time.Hour,
	}
}

func (p Policy) normalized() (Policy, error) {
	if p.Now.IsZero() {
		p.Now = time.Now()
	}
	if p.ClockSkew < 0 || p.MaxFreshness < 0 {
		return p, fmt.Errorf("%w: durations must not be negative", ErrInvalidPolicy)
	}
	if p.ClockSkew == 0 {
		p.ClockSkew = 5 * time.Minute
	}
	if p.MaxFreshness == 0 {
		p.MaxFreshness = 7 * 24 * time.Hour
	}
	return p, nil
}

// Result is the verified status for the requested target certificate.
type Result struct {
	Status         CertStatusKind
	Response       *OCSPResponse
	SingleResponse *SingleResponse
	Signer         *x509.Certificate
	SignerKind     SignerKind
	Policy         Policy
}

// VerifyResponse strictly parses and verifies one DER OCSP response for
// target, using issuer as the canonical issuer CA and delegation root.
func VerifyResponse(rawOCSP []byte, target, issuer *x509.Certificate, policy Policy) (*Result, error) {
	normalizedPolicy, err := policy.normalized()
	if err != nil {
		return nil, err
	}
	if target == nil || issuer == nil {
		return nil, fmt.Errorf("target and issuer certificates are required")
	}

	response, err := ParseOCSPResponse(rawOCSP)
	if err != nil {
		return nil, err
	}
	if response.Status != OCSPStatusSuccessful {
		return nil, fmt.Errorf("%w: responseStatus=%d", ErrUnsupportedStatus, response.Status)
	}
	if response.Basic == nil || !response.ResponseType.Equal(OIDOCSPBasic) {
		return nil, fmt.Errorf("%w: responseType=%s", ErrUnsupportedResponseType, response.ResponseType.String())
	}
	basic := response.Basic
	if basic.TBS == nil {
		return nil, fmt.Errorf("%w: missing parsed ResponseData", ErrMalformedDER)
	}

	signer, signerKind, err := verifySigner(basic, issuer, normalizedPolicy.Now)
	if err != nil {
		return nil, err
	}

	var matched *SingleResponse
	for index := range basic.TBS.Responses {
		candidate := &basic.TBS.Responses[index]
		matches, err := certIDMatches(candidate.CertID, target, issuer, normalizedPolicy.AllowSHA1)
		if err != nil {
			return nil, err
		}
		if matches {
			matched = candidate
			break
		}
	}
	if matched == nil {
		return nil, fmt.Errorf("%w: no SingleResponse matches target serial %s and issuer identity",
			ErrCertIDMismatch, target.SerialNumber.String())
	}

	if err := validateTimeWindow(matched, normalizedPolicy); err != nil {
		return nil, err
	}
	if basic.TBS.ProducedAt.After(normalizedPolicy.Now.Add(normalizedPolicy.ClockSkew)) {
		return nil, fmt.Errorf("%w: producedAt=%s now=%s", ErrProducedAtFuture,
			basic.TBS.ProducedAt.Format(time.RFC3339), normalizedPolicy.Now.Format(time.RFC3339))
	}

	if len(normalizedPolicy.ExpectedNonce) > 0 {
		if err := verifyResponseNonce(basic.TBS.Extensions, normalizedPolicy.ExpectedNonce); err != nil {
			return nil, err
		}
	}

	return &Result{
		Status:         matched.Status.Kind,
		Response:       response,
		SingleResponse: matched,
		Signer:         signer,
		SignerKind:     signerKind,
		Policy:         normalizedPolicy,
	}, nil
}

func verifySigner(basic *BasicOCSPResponse, issuer *x509.Certificate, now time.Time) (*x509.Certificate, SignerKind, error) {
	directError := verifyOCSPSignature(basic, issuer.PublicKey)
	if directError == nil {
		if err := responderIDMatches(basic.TBS.ResponderID, issuer); err != nil {
			return nil, SignerUnknown, err
		}
		return issuer, SignerCA, nil
	}

	var signatureVerifiedCerts []*x509.Certificate
	var lastSignatureError error
	for _, responder := range basic.Certificates {
		if err := verifyOCSPSignature(basic, responder.PublicKey); err == nil {
			signatureVerifiedCerts = append(signatureVerifiedCerts, responder)
		} else {
			lastSignatureError = err
		}
	}

	var authorizationError error
	var identityError error
	for _, responder := range signatureVerifiedCerts {
		if err := authorizeDelegatedResponder(responder, issuer, now); err != nil {
			authorizationError = err
			continue
		}
		if err := responderIDMatches(basic.TBS.ResponderID, responder); err != nil {
			identityError = err
			continue
		}
		return responder, SignerDelegatedResponder, nil
	}

	if authorizationError != nil {
		return nil, SignerUnknown, authorizationError
	}
	if identityError != nil {
		return nil, SignerUnknown, identityError
	}
	if len(basic.Certificates) == 0 {
		return nil, SignerUnknown, fmt.Errorf("%w: direct issuer key did not verify OCSP signature: %v", ErrSignature, directError)
	}
	if len(signatureVerifiedCerts) == 0 {
		return nil, SignerUnknown, fmt.Errorf("%w: no embedded certificate verified signature; direct error: %v; embedded error: %v",
			ErrNoSigner, directError, lastSignatureError)
	}
	return nil, SignerUnknown, fmt.Errorf("%w: no authorized matching responder certificate", ErrUnauthorizedResponder)
}

func validateTimeWindow(response *SingleResponse, policy Policy) error {
	now := policy.Now
	skew := policy.ClockSkew

	if response.ThisUpdate.After(now.Add(skew)) {
		return fmt.Errorf("%w: thisUpdate=%s is after now+skew=%s", ErrThisUpdateFuture,
			response.ThisUpdate.Format(time.RFC3339), now.Add(skew).Format(time.RFC3339))
	}
	if response.NextUpdate == nil {
		return fmt.Errorf("%w: thisUpdate=%s", ErrMissingNextUpdate, response.ThisUpdate.Format(time.RFC3339))
	}
	nextUpdate := *response.NextUpdate
	if nextUpdate.Before(response.ThisUpdate) {
		return fmt.Errorf("%w: nextUpdate=%s precedes thisUpdate=%s", ErrInvalidTimeWindow,
			nextUpdate.Format(time.RFC3339), response.ThisUpdate.Format(time.RFC3339))
	}
	if now.Add(-skew).After(nextUpdate) {
		return fmt.Errorf("%w: nextUpdate=%s is before now-skew=%s", ErrResponseExpired,
			nextUpdate.Format(time.RFC3339), now.Add(-skew).Format(time.RFC3339))
	}
	freshness := nextUpdate.Sub(response.ThisUpdate)
	if freshness > policy.MaxFreshness {
		return fmt.Errorf("%w: window=%s exceeds maximum=%s", ErrFreshnessTooLarge, freshness, policy.MaxFreshness)
	}
	return nil
}

func verifyResponseNonce(extensions []Extension, expected []byte) error {
	nonceExtension := findExtension(extensions, OIDOCSPNonce)
	if nonceExtension == nil {
		return fmt.Errorf("%w: OID %s", ErrNonceMissing, OIDOCSPNonce.String())
	}
	actual, err := extensionOCTETValue(nonceExtension)
	if err != nil {
		return err
	}
	if subtle.ConstantTimeCompare(actual, expected) != 1 {
		return fmt.Errorf("%w", ErrNonceMismatch)
	}
	return nil
}
