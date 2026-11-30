package openpgp

import "errors"

// Sentinel errors are wrapped by the more descriptive errors returned by this
// package. Callers should use errors.Is when testing for a particular class of
// failure.
var (
	ErrMalformedPacket          = errors.New("openpgp: malformed packet")
	ErrTruncatedPacket          = errors.New("openpgp: truncated packet")
	ErrUnsupportedPacket        = errors.New("openpgp: unsupported packet")
	ErrUnknownCriticalSubpacket = errors.New("openpgp: unknown critical signature subpacket")
	ErrUnauthenticatedSubpacket = errors.New("openpgp: security subpacket is not authenticated")
	ErrInvalidSignature         = errors.New("openpgp: invalid signature")
	ErrUnsignedPayload          = errors.New("openpgp: payload is not covered by the signature")
	ErrInvalidBinding           = errors.New("openpgp: invalid key binding")
	ErrRevokedKey               = errors.New("openpgp: revoked key")
	ErrExpiredKey               = errors.New("openpgp: expired key")
	ErrExpiredSignature         = errors.New("openpgp: expired signature")
)
