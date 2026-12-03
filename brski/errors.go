package brski

import "errors"

// Sentinel rejection reasons returned by the package. Callers should use
// errors.Is to classify failures; returned errors wrap the relevant sentinel
// with contextual detail.
var (
	// ErrInvalidVoucher means the document is not a syntactically valid
	// RFC 8366 ietf-voucher:voucher JSON document.
	ErrInvalidVoucher = errors.New("brski: invalid RFC 8366 voucher")

	// ErrUnknownField means the JSON contains a key outside the strict
	// RFC 8366 voucher schema (at the wrapper or voucher object level).
	ErrUnknownField = errors.New("brski: unknown voucher field")

	// ErrDuplicateKey means a JSON object contains the same key more than once.
	ErrDuplicateKey = errors.New("brski: duplicate JSON object key")

	// ErrTrailingData means bytes remain after the single voucher JSON value.
	ErrTrailingData = errors.New("brski: trailing data after voucher JSON")

	// ErrBadTimestamp means created-on or expires-on is not RFC 3339.
	ErrBadTimestamp = errors.New("brski: invalid RFC 3339 timestamp")

	// ErrBadAssertion means the assertion value is not one of the allowed
	// RFC 8366 enumerations.
	ErrBadAssertion = errors.New("brski: invalid assertion enumeration")

	// ErrBadEncoding means a Base64 field could not be decoded.
	ErrBadEncoding = errors.New("brski: invalid Base64 field encoding")

	// ErrBadCertificate means pinned-domain-cert is not a DER X.509 cert.
	ErrBadCertificate = errors.New("brski: invalid pinned-domain-cert X.509")

	// ErrNonceTooShort means the decoded nonce has fewer than MinNonceLength bytes.
	ErrNonceTooShort = errors.New("brski: voucher nonce is shorter than 16 bytes")

	// ErrInvalidRequest means the caller supplied incomplete or inconsistent
	// verification inputs.
	ErrInvalidRequest = errors.New("brski: invalid verification request")

	// ErrSignature means the caller-supplied outer signature callback rejected
	// the voucher (signature does not chain to a trusted MASA anchor).
	ErrSignature = errors.New("brski: outer voucher signature verification failed")

	// ErrAssertionTooLow means the voucher assertion rank is below Policy.MinAssertion.
	ErrAssertionTooLow = errors.New("brski: voucher assertion level below required minimum")

	// ErrExpired means now is not strictly before expires-on.
	ErrExpired = errors.New("brski: voucher has expired")

	// ErrNotYetValid means now is before created-on.
	ErrNotYetValid = errors.New("brski: voucher is not yet valid")

	// ErrFreshnessMissing means the voucher carries neither nonce nor expires-on,
	// so no freshness bound can be enforced.
	ErrFreshnessMissing = errors.New("brski: voucher carries neither nonce nor expires-on")

	// ErrSerialMismatch means voucher serial-number differs from the Pledge
	// IDevID certificate serial number.
	ErrSerialMismatch = errors.New("brski: voucher serial-number does not match IDevID")

	// ErrIssuerMismatch means idevid-issuer (IDevID Authority Key Identifier)
	// does not match the Pledge IDevID issuer identifier.
	ErrIssuerMismatch = errors.New("brski: idevid-issuer does not match IDevID issuer")

	// ErrDomainAnchorMismatch means the presented Registrar TLS chain does not
	// validate against the voucher pinned-domain-cert anchor.
	ErrDomainAnchorMismatch = errors.New("brski: registrar chain is not anchored by pinned-domain-cert")

	// ErrNonceRequired means the real-time policy requires a live voucher nonce
	// but the voucher is nonce-less (offline downgrade).
	ErrNonceRequired = errors.New("brski: real-time bootstrap requires a voucher nonce")

	// ErrNonceMismatch means the voucher nonce is not equal to the Pledge's
	// session random value.
	ErrNonceMismatch = errors.New("brski: voucher nonce does not match Pledge session nonce")

	// ErrNonceReplay means the nonce (and therefore the voucher) was already
	// consumed by a previous successful verification.
	ErrNonceReplay = errors.New("brski: voucher nonce replay detected")
)
