package aceoscore

import (
	"errors"
	"fmt"
)

// Sentinel errors for the ACE-OAuth / OSCORE RS component. Callers should
// use errors.Is to classify failures; wrapped errors carry contextual detail.
var (
	// ErrConfiguration indicates an invalid component configuration.
	ErrConfiguration = errors.New("aceoscore: invalid configuration")

	// ErrCBOR indicates malformed or unsupported CBOR data.
	ErrCBOR = errors.New("aceoscore: invalid CBOR")

	// ErrTokenProtector indicates failure of the injected COSE/CWT
	// verification or decryption boundary.
	ErrTokenProtector = errors.New("aceoscore: CWT protection verification failed")

	// ErrMalformedToken indicates a token that cannot be parsed as a CWT.
	ErrMalformedToken = errors.New("aceoscore: malformed CWT access token")

	// ErrMissingClaim indicates a required CWT claim is absent or empty.
	ErrMissingClaim = errors.New("aceoscore: missing required CWT claim")

	// ErrIssuerMismatch indicates the iss claim does not match the trusted AS.
	ErrIssuerMismatch = errors.New("aceoscore: CWT issuer mismatch")

	// ErrAudienceMismatch indicates the aud claim does not target this RS.
	ErrAudienceMismatch = errors.New("aceoscore: CWT audience mismatch")

	// ErrTokenExpired indicates the exp claim has passed.
	ErrTokenExpired = errors.New("aceoscore: CWT expired")

	// ErrTokenNotYetValid indicates the nbf claim is still in the future.
	ErrTokenNotYetValid = errors.New("aceoscore: CWT not yet valid")

	// ErrCTIReplay indicates a CWT ID has already been consumed.
	ErrCTIReplay = errors.New("aceoscore: CWT ID replay detected")

	// ErrMalformedMaterial indicates an invalid OSCORE_Input_Material.
	ErrMalformedMaterial = errors.New("aceoscore: malformed OSCORE_Input_Material")

	// ErrUnsupportedAlgorithm indicates an algorithm is missing, unknown or
	// outside the configured allow-list (no silent weak-default fallback).
	ErrUnsupportedAlgorithm = errors.New("aceoscore: unsupported or missing OSCORE algorithm")

	// ErrNonceInvalid indicates N1/N2 is empty or shorter than the policy.
	ErrNonceInvalid = errors.New("aceoscore: invalid OSCORE nonce")

	// ErrRecipientIDConflict indicates Sender ID == Recipient ID inside a
	// negotiated context.
	ErrRecipientIDConflict = errors.New("aceoscore: OSCORE Sender ID and Recipient ID conflict")

	// ErrRecipientIDCollision indicates an ID already belongs to another
	// active security context (cross-client collision).
	ErrRecipientIDCollision = errors.New("aceoscore: OSCORE Recipient ID collision")

	// ErrScopeDenied indicates the requested scope is not granted by the token.
	ErrScopeDenied = errors.New("aceoscore: scope not authorized")

	// ErrContextExpired indicates the bound token lifetime has elapsed.
	ErrContextExpired = errors.New("aceoscore: OSCORE context expired")

	// ErrContextRevoked indicates the context was revoked by the RS.
	ErrContextRevoked = errors.New("aceoscore: OSCORE context revoked")

	// ErrReplay indicates an already-consumed Partial IV.
	ErrReplay = errors.New("aceoscore: OSCORE Partial IV replay")

	// ErrOutsideWindow indicates a Partial IV older than the replay window.
	ErrOutsideWindow = errors.New("aceoscore: Partial IV outside replay window")

	// ErrContextNotFound indicates no active context matches the selector.
	ErrContextNotFound = errors.New("aceoscore: OSCORE security context not found")
)

// Error wraps a sentinel with a human-readable detail string while preserving
// errors.Is/As behaviour through Unwrap.
type Error struct {
	Sentinel error
	Detail   string
}

func (e *Error) Error() string {
	if e.Detail == "" {
		return e.Sentinel.Error()
	}
	return e.Sentinel.Error() + ": " + e.Detail
}

// Unwrap exposes the sentinel for errors.Is.
func (e *Error) Unwrap() error { return e.Sentinel }

// wrap returns an *Error joining sentinel and detail.
func wrap(sentinel error, format string, args ...any) error {
	return &Error{Sentinel: sentinel, Detail: fmt.Sprintf(format, args...)}
}
