package certverify

import "errors"

// Sentinel errors returned by this package. Callers should use errors.Is
// when classifying verification failures.
var (
	ErrMalformedCertificate       = errors.New("certverify: malformed certificate")
	ErrUnsupportedCertificateType = errors.New("certverify: unsupported certificate type")
	ErrUnsupportedKeyType         = errors.New("certverify: unsupported key type")

	ErrUnsupportedSignatureAlgorithm = errors.New("certverify: unsupported signature algorithm")
	ErrInvalidSignature              = errors.New("certverify: invalid certificate signature")
	ErrUntrustedCA                   = errors.New("certverify: certificate authority is not trusted")

	ErrCertificateTypeMismatch = errors.New("certverify: certificate type does not match authentication context")
	ErrCertificateNotYetValid  = errors.New("certverify: certificate is not yet valid")
	ErrCertificateExpired      = errors.New("certverify: certificate has expired")
	ErrInvalidValidityPeriod   = errors.New("certverify: invalid certificate validity period")
	ErrValidityPeriodTooLong   = errors.New("certverify: certificate validity period exceeds policy")

	ErrEmptyValidPrincipals = errors.New("certverify: certificate has no valid principals")
	ErrPrincipalMismatch    = errors.New("certverify: target principal is not authorized")

	ErrUnknownCriticalOption = errors.New("certverify: unknown critical option")
	ErrInvalidCriticalOption = errors.New("certverify: invalid critical option")
	ErrSourceAddressRequired = errors.New("certverify: source-address critical option is required")
	ErrSourceAddressMismatch = errors.New("certverify: source address is not authorized")
)
