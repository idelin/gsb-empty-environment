package openpgp

import (
	"errors"
	"fmt"
)

var (
	// ErrTruncated indicates that a packet header or body ended before the
	// declared length was available.
	ErrTruncated = errors.New("openpgp: truncated packet")
	// ErrInvalidPacket indicates a malformed or non-canonical packet header.
	ErrInvalidPacket = errors.New("openpgp: invalid packet")
	// ErrUnsupportedTag indicates a packet tag that this verifier does not
	// accept in an untrusted message.
	ErrUnsupportedTag = errors.New("openpgp: unsupported packet tag")
	// ErrPacketTooLarge is returned before allocating a body that exceeds the
	// configured per-packet limit.
	ErrPacketTooLarge = errors.New("openpgp: packet exceeds size limit")
	// ErrMessageTooLarge is returned when the complete packet stream exceeds
	// the configured message limit.
	ErrMessageTooLarge = errors.New("openpgp: message exceeds size limit")
	// ErrTooManyPackets is returned when a stream contains more packets than
	// the configured limit. It is a cheap defense against tiny-packet floods.
	ErrTooManyPackets = errors.New("openpgp: too many packets")
	// ErrCompressionBomb indicates that decompression exceeded the configured
	// expansion ceiling.
	ErrCompressionBomb = errors.New("openpgp: compressed data exceeds expansion limit")
	// ErrNestedCompression indicates compressed data nested beyond the allowed
	// depth. The secure default permits one compression layer.
	ErrNestedCompression = errors.New("openpgp: nested compressed data")
	// ErrUnsupportedCompression indicates an unavailable compression
	// algorithm.
	ErrUnsupportedCompression = errors.New("openpgp: unsupported compression algorithm")
	// ErrInsecureTag9 is returned for the obsolete Symmetrically Encrypted
	// Data packet. This packet has no MDC and is the Efail downgrade vector.
	ErrInsecureTag9 = errors.New("openpgp: tag 9 has no MDC integrity protection")
	// ErrNotSEIPD indicates that a packet other than Tag 18 was supplied to
	// the SEIPD verifier.
	ErrNotSEIPD = errors.New("openpgp: packet is not SEIPD")
	// ErrUnsupportedSEIPDVersion indicates anything other than the strict
	// SEIPD version 1 profile.
	ErrUnsupportedSEIPDVersion = errors.New("openpgp: unsupported SEIPD version")
	// ErrMissingMDC indicates that the authenticated plaintext does not end
	// with the required 22-octet MDC packet.
	ErrMissingMDC = errors.New("openpgp: missing MDC")
	// ErrMDCMismatch indicates that the MDC SHA-1 digest did not match.
	ErrMDCMismatch = errors.New("openpgp: MDC authentication failed")
	// ErrSEIPDCheckBytes indicates that the duplicated two-octet session-key
	// check prefix did not match.
	ErrSEIPDCheckBytes = errors.New("openpgp: SEIPD session-key check failed")
	// ErrInvalidCipher is returned for unsupported or inconsistent cipher
	// parameters.
	ErrInvalidCipher = errors.New("openpgp: invalid symmetric cipher")
	// ErrUnhashedTrustField indicates that a subpacket that influences trust
	// was found in the unauthenticated unhashed area.
	ErrUnhashedTrustField = errors.New("openpgp: trust-affecting subpacket is unhashed")
	// ErrDuplicateSubpacket indicates an ambiguous repeated trust subpacket.
	ErrDuplicateSubpacket = errors.New("openpgp: duplicate signature subpacket")
	// ErrUnknownCriticalSubpacket indicates a critical subpacket whose meaning
	// this implementation cannot safely honor.
	ErrUnknownCriticalSubpacket = errors.New("openpgp: unknown critical signature subpacket")
	// ErrUnsupportedSignatureVersion indicates a signature version other than
	// v4 or v6.
	ErrUnsupportedSignatureVersion = errors.New("openpgp: unsupported signature version")
	// ErrUnsupportedHash indicates an unavailable or unsafe hash algorithm.
	ErrUnsupportedHash = errors.New("openpgp: unsupported hash algorithm")
	// ErrUnsupportedPublicKeyAlgorithm indicates an unavailable public-key
	// algorithm.
	ErrUnsupportedPublicKeyAlgorithm = errors.New("openpgp: unsupported public-key algorithm")
	// ErrInvalidPublicKey indicates malformed public-key material.
	ErrInvalidPublicKey = errors.New("openpgp: invalid public key")
	// ErrInvalidSignature indicates malformed signature material.
	ErrInvalidSignature = errors.New("openpgp: invalid signature")
	// ErrSignatureMismatch indicates that cryptographic signature validation
	// failed.
	ErrSignatureMismatch = errors.New("openpgp: signature verification failed")
	// ErrIssuerMismatch indicates that a hashed issuer fingerprint does not
	// identify the key used for verification.
	ErrIssuerMismatch = errors.New("openpgp: issuer fingerprint mismatch")
	// ErrIssuerNotHashed indicates that trust-relevant issuer information was
	// only present in the unhashed area.
	ErrIssuerNotHashed = errors.New("openpgp: issuer fingerprint is not hashed")
	// ErrMissingPrimaryKeyBinding indicates that a signing-capable subkey has
	// no embedded primary-key binding signature (type 0x19).
	ErrMissingPrimaryKeyBinding = errors.New("openpgp: signing subkey lacks primary-key binding signature")
	// ErrInvalidPrimaryKeyBinding indicates an invalid embedded reverse
	// binding signature.
	ErrInvalidPrimaryKeyBinding = errors.New("openpgp: invalid primary-key binding signature")
	// ErrNotSubkeyBinding indicates a packet that is not a subkey binding
	// signature (type 0x18).
	ErrNotSubkeyBinding = errors.New("openpgp: not a subkey binding signature")
	// ErrKeyExpired indicates that a trusted expiration field proves the key
	// or signature is no longer valid.
	ErrKeyExpired = errors.New("openpgp: key or signature expired")
)

// ParseError adds the byte offset at which packet parsing failed.
type ParseError struct {
	Offset int64
	Err    error
}

func (e *ParseError) Error() string {
	if e == nil || e.Err == nil {
		return "openpgp: parse error"
	}
	return fmt.Sprintf("openpgp: parse error at offset %d: %v", e.Offset, e.Err)
}

func (e *ParseError) Unwrap() error {
	if e == nil {
		return nil
	}
	return e.Err
}

func parseError(offset int64, err error) error {
	if err == nil {
		return nil
	}
	return &ParseError{Offset: offset, Err: err}
}
