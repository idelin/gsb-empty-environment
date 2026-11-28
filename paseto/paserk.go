package paseto

import (
	"crypto/ed25519"
)

// PASERK v4 key identifiers use BLAKE2b-264: an unkeyed 33-byte BLAKE2b hash
// of the domain-separation byte 0x02 followed by the key material. The result
// is unpadded base64url and prefixed with "k4.lid." / "k4.pid.".

const (
	paserkDomainLIDPID byte = 0x02
	paserkPrefixLID         = "k4.lid."
	paserkPrefixPID         = "k4.pid."

	// footerKeyID is the JSON field carrying a PASERK key identifier.
	footerKeyID = "kid"
)

// LocalKeyID returns the PASERK "k4.lid." identifier of a 32-byte symmetric
// v4.local key.
func LocalKeyID(symmetricKey []byte) (string, error) {
	if len(symmetricKey) != 32 {
		return "", ErrInvalidKey
	}
	digest := blake2bSum(33, []byte{paserkDomainLIDPID}, symmetricKey)
	return paserkPrefixLID + base64URLEncode(digest), nil
}

// PublicKeyID returns the PASERK "k4.pid." identifier of an Ed25519 public key.
func PublicKeyID(publicKey ed25519.PublicKey) (string, error) {
	if len(publicKey) != ed25519.PublicKeySize {
		return "", ErrInvalidKey
	}
	digest := blake2bSum(33, []byte{paserkDomainLIDPID}, publicKey)
	return paserkPrefixPID + base64URLEncode(digest), nil
}

// embedKeyIDJSON injects "kid" into a JSON-object footer. An empty footer
// becomes {"kid":"..."}, an existing JSON object gets the field set, and any
// other footer shape (including non-object JSON) is rejected.
func embedKeyIDJSON(footer []byte, kid string) ([]byte, error) {
	if len(footer) == 0 {
		return []byte(`{"` + footerKeyID + `":"` + kid + `"}`), nil
	}

	obj, err := decodeJSONObjectStrict(footer)
	if err != nil {
		return nil, ErrInvalidFooter
	}
	obj[footerKeyID] = kid
	return marshalJSON(obj)
}

// verifyFooterKeyID requires a JSON-object footer whose "kid" equals expected
// using a constant-time comparison. Missing, malformed or foreign identifiers
// all fail closed.
func verifyFooterKeyID(footer []byte, expected string) error {
	obj, err := decodeJSONObjectStrict(footer)
	if err != nil {
		return ErrKeyIDMismatch
	}
	raw, ok := obj[footerKeyID]
	if !ok {
		return ErrKeyIDMismatch
	}
	kid, ok := raw.(string)
	if !ok {
		return ErrKeyIDMismatch
	}
	if constantTimeEqualString(kid, expected) != 1 {
		return ErrKeyIDMismatch
	}
	return nil
}
