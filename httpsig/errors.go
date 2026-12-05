package httpsig

import "errors"

// Sentinel failures returned by Verifier.Verify. Callers should use
// errors.Is to distinguish attack classes and drive gateway responses.
var (
	// ErrMalformedHeader indicates that a Signature-Input or Signature
	// header is not a valid RFC 8941 dictionary or has the wrong shape.
	ErrMalformedHeader = errors.New("httpsig: malformed signature header")
	// ErrLabelMissing indicates that a policy-required label is absent
	// from Signature-Input or Signature.
	ErrLabelMissing = errors.New("httpsig: required signature label missing")
	// ErrDuplicateComponent indicates that the covered list repeats a
	// component identity, including parameter-identical duplicates.
	ErrDuplicateComponent = errors.New("httpsig: duplicate covered component")
	// ErrCoverage indicates that the covered list does not satisfy the
	// policy minimum coverage set.
	ErrCoverage = errors.New("httpsig: required coverage not satisfied")
	// ErrUnknownKey indicates that the key directory has no entry for the
	// declared keyid.
	ErrUnknownKey = errors.New("httpsig: unknown keyid")
	// ErrKeyBinding indicates that the declared alg does not match the
	// algorithm/key type bound to the keyid in the directory (algorithm
	// confusion or key-type mismatch).
	ErrKeyBinding = errors.New("httpsig: keyid/algorithm binding mismatch")
	// ErrAlgorithmDenied indicates that the declared algorithm is unknown
	// or excluded by the policy allowlist (downgrade rejection).
	ErrAlgorithmDenied = errors.New("httpsig: algorithm not permitted by policy")
	// ErrTimestamp indicates that created/expires fail the time window
	// checks (future clock skew, expired signature or inverted window).
	ErrTimestamp = errors.New("httpsig: signature time window invalid")
	// ErrSignature indicates that the caller verify callback rejected the
	// signature over the reconstructed base (tampering or bad key).
	ErrSignature = errors.New("httpsig: signature verification failed")
	// ErrReplay indicates that the (keyid, nonce, tag) or signature
	// fingerprint was already consumed inside the bounded replay window.
	ErrReplay = errors.New("httpsig: replayed signature rejected")
	// ErrComponent indicates that a covered component cannot be resolved
	// against the message (unknown derived component, missing/duplicate
	// query parameter, missing status, ...).
	ErrComponent = errors.New("httpsig: cannot resolve covered component")
	// ErrUnsupportedAlgorithm indicates that the built-in stdlib verifier
	// does not implement the requested algorithm.
	ErrUnsupportedAlgorithm = errors.New("httpsig: unsupported signature algorithm")
)
