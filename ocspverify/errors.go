package ocspverify

import "errors"

var (
	ErrUnsupportedStatus       = errors.New("ocspverify: OCSP response status is not successful")
	ErrUnsupportedResponseType = errors.New("ocspverify: responseType is not id-pkix-ocsp-basic")
	ErrSignature               = errors.New("ocspverify: OCSP signature verification failed")
	ErrUnsupportedSignature    = errors.New("ocspverify: unsupported signature algorithm")
	ErrCertIDMismatch          = errors.New("ocspverify: CertID does not match target certificate and issuer")
	ErrSHA1Disabled            = errors.New("ocspverify: SHA-1 CertID is disabled by policy")
	ErrUnsupportedDigest       = errors.New("ocspverify: unsupported CertID hash algorithm")
	ErrMissingNextUpdate       = errors.New("ocspverify: SingleResponse missing required nextUpdate")
	ErrThisUpdateFuture        = errors.New("ocspverify: thisUpdate is beyond allowed clock skew")
	ErrResponseExpired         = errors.New("ocspverify: nextUpdate is before the allowed freshness window")
	ErrFreshnessTooLarge       = errors.New("ocspverify: nextUpdate-thisUpdate exceeds policy maximum freshness")
	ErrInvalidTimeWindow       = errors.New("ocspverify: invalid OCSP time window")
	ErrProducedAtFuture        = errors.New("ocspverify: producedAt is beyond allowed clock skew")
	ErrNonceMissing            = errors.New("ocspverify: expected Nonce extension is absent")
	ErrNonceMismatch           = errors.New("ocspverify: OCSP Nonce does not match request")
	ErrUnauthorizedResponder   = errors.New("ocspverify: delegated OCSP responder is not authorized")
	ErrResponderIdentity       = errors.New("ocspverify: ResponderID does not match signing certificate")
	ErrCertificateChain        = errors.New("ocspverify: responder certificate is not directly issued by the configured issuer")
	ErrCertificateValidity     = errors.New("ocspverify: responder certificate is outside its validity period")
	ErrNoSigner                = errors.New("ocspverify: no embedded certificate matches the OCSP signature")
	ErrInvalidPolicy           = errors.New("ocspverify: invalid verification policy")
)
