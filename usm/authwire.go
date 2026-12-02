package usm

import (
	"crypto/hmac"
	"fmt"
)

// AuthenticationValueOffset returns the absolute offset and length of the
// msgAuthenticationParameters OCTET STRING value in a complete SNMP message.
func AuthenticationValueOffset(wire []byte) (int, int, error) {
	outer, err := readBERTLV(wire, 0)
	if err != nil {
		return 0, 0, fmt.Errorf("%w: %v", ErrInvalidMessage, err)
	}
	outerChildren, err := berChildren(wire, outer)
	if err != nil {
		return 0, 0, fmt.Errorf("%w: %v", ErrInvalidMessage, err)
	}
	if len(outerChildren) != 4 || outerChildren[2].tag != 0x04 {
		return 0, 0, fmt.Errorf("%w: securityParameters field not found", ErrInvalidMessage)
	}

	securitySequence, err := readBERTLV(wire, outerChildren[2].contentStart)
	if err != nil {
		return 0, 0, fmt.Errorf("%w: %v", ErrInvalidSecurityParams, err)
	}
	if securitySequence.tag != 0x30 {
		return 0, 0, fmt.Errorf("%w: security parameters are not a SEQUENCE", ErrInvalidSecurityParams)
	}
	securityChildren, err := berChildren(wire, securitySequence)
	if err != nil {
		return 0, 0, fmt.Errorf("%w: %v", ErrInvalidSecurityParams, err)
	}
	if len(securityChildren) != 6 || securityChildren[4].tag != 0x04 {
		return 0, 0, fmt.Errorf("%w: authentication parameters field not found", ErrInvalidSecurityParams)
	}
	authChild := securityChildren[4]
	return authChild.contentStart, authChild.length, nil
}

// AuthenticateWire zeroes the authentication field in a copy of wire, computes
// HMAC-SHA-256 over the complete zero-auth message, and patches the digest.
func AuthenticateWire(wire, authKey []byte) ([]byte, error) {
	offset, length, err := AuthenticationValueOffset(wire)
	if err != nil {
		return nil, err
	}
	if length != AuthDigestSize {
		return nil, fmt.Errorf("%w: field length %d", ErrAuthParameterLength, length)
	}
	if len(authKey) == 0 {
		return nil, fmt.Errorf("%w: empty authentication key", ErrInvalidConfiguration)
	}

	zeroed := append([]byte(nil), wire...)
	for i := offset; i < offset+length; i++ {
		zeroed[i] = 0
	}
	digest := HMACSHA256(authKey, zeroed)

	authenticated := append([]byte(nil), wire...)
	copy(authenticated[offset:offset+length], digest)
	return authenticated, nil
}

// VerifyWire extracts the received digest, zeroes the authentication field,
// recomputes HMAC-SHA-256, and performs a constant-time comparison.
func VerifyWire(wire, authKey []byte) error {
	offset, length, err := AuthenticationValueOffset(wire)
	if err != nil {
		return err
	}
	if length != AuthDigestSize {
		return fmt.Errorf("%w: field length %d", ErrAuthParameterLength, length)
	}
	if len(authKey) == 0 {
		return fmt.Errorf("%w: empty authentication key", ErrInvalidConfiguration)
	}

	received := append([]byte(nil), wire[offset:offset+length]...)
	zeroed := append([]byte(nil), wire...)
	for i := offset; i < offset+length; i++ {
		zeroed[i] = 0
	}
	expected := HMACSHA256(authKey, zeroed)
	if !hmac.Equal(received, expected) {
		return ErrAuthDigestMismatch
	}
	return nil
}
