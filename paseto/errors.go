package paseto

import "errors"

// Sentinel errors. Callers should use errors.Is to distinguish failure modes.
var (
	// ErrMalformedToken is returned when a token violates the structural
	// PASETO v4 rules (wrong number of segments, bad header, bad base64url,
	// payload shorter than the fixed-size nonce/signature/tag, ...).
	ErrMalformedToken = errors.New("paseto: malformed token")

	// ErrUnsupportedVersion is returned when the token header is not "v4".
	ErrUnsupportedVersion = errors.New("paseto: unsupported protocol version (only v4 is accepted)")

	// ErrUnsupportedPurpose is returned when the header purpose is neither
	// "public" nor "local". This blocks purpose/version downgrade attempts.
	ErrUnsupportedPurpose = errors.New("paseto: unsupported purpose (only v4.public and v4.local are accepted)")

	// ErrInvalidBase64URL is returned by the strict unpadded base64url decoder
	// on padding, whitespace, alphabet violations or non-canonical tail bits.
	ErrInvalidBase64URL = errors.New("paseto: invalid unpadded base64url encoding")

	// ErrInvalidKey is returned for keys with an unsupported length/type.
	ErrInvalidKey = errors.New("paseto: invalid key")

	// ErrInvalidFooter is returned for footers that are too large, not a JSON
	// object where a JSON object is required, or exceed the nesting limit.
	ErrInvalidFooter = errors.New("paseto: invalid footer")

	// ErrInvalidSignature is returned when an Ed25519 signature check fails,
	// including when the footer or implicit assertion has been tampered with.
	ErrInvalidSignature = errors.New("paseto: invalid v4.public signature")

	// ErrInvalidTag is returned when the BLAKE2b-256 authentication tag does
	// not match. The tag is always verified before any decryption happens.
	ErrInvalidTag = errors.New("paseto: invalid v4.local authentication tag")

	// ErrKeyIDMismatch is returned when a footer "kid" does not match the
	// PASERK key identifier bound to the verifying key.
	ErrKeyIDMismatch = errors.New("paseto: footer kid does not match the expected PASERK key id")

	// ErrClaimValidation is returned when a registered claim fails validation.
	ErrClaimValidation = errors.New("paseto: claim validation failed")
)
