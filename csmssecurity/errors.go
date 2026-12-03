package csmssecurity

import "errors"

var (
	// ErrInvalidConfiguration identifies an unusable security policy or
	// constructor argument.
	ErrInvalidConfiguration = errors.New("csmssecurity: invalid configuration")

	// ErrInvalidInput identifies malformed caller input.
	ErrInvalidInput = errors.New("csmssecurity: invalid input")

	// ErrInsecureTransport identifies a connection that is not protected by
	// an acceptable TLS version and cipher suite.
	ErrInsecureTransport = errors.New("csmssecurity: insecure transport")

	// ErrSubprotocol identifies a missing or non-OCPP-2.0.1 WebSocket
	// subprotocol offer.
	ErrSubprotocol = errors.New("csmssecurity: unsupported websocket subprotocol")

	// ErrSecurityDowngrade identifies a request that would fall below the
	// configured minimum Security Profile.
	ErrSecurityDowngrade = errors.New("csmssecurity: security profile downgrade rejected")

	// ErrAuthentication identifies a failed Basic or client-certificate
	// authentication attempt.
	ErrAuthentication = errors.New("csmssecurity: authentication failed")

	// ErrClientCertificate identifies an invalid, untrusted, expired, or
	// identity-mismatched client certificate.
	ErrClientCertificate = errors.New("csmssecurity: invalid client certificate")

	// ErrInvalidCredential identifies a malformed or weak stored credential.
	ErrInvalidCredential = errors.New("csmssecurity: invalid credential")

	// ErrDuplicateCredential identifies an attempt to overwrite an existing
	// Basic credential without an explicit replacement.
	ErrDuplicateCredential = errors.New("csmssecurity: duplicate credential")

	// ErrCertificateState identifies a certificate lifecycle operation that is
	// not valid in the current state.
	ErrCertificateState = errors.New("csmssecurity: invalid certificate state transition")

	// ErrCertificateIssuance identifies a CSR or certificate-authority
	// failure.
	ErrCertificateIssuance = errors.New("csmssecurity: certificate issuance failed")

	// ErrCertificateExpired identifies a certificate outside its validity
	// interval.
	ErrCertificateExpired = errors.New("csmssecurity: certificate expired or not yet valid")

	// ErrRotationProof identifies an absent, stale, replayed, or invalid
	// proof of possession during certificate rotation.
	ErrRotationProof = errors.New("csmssecurity: invalid certificate rotation proof")

	// ErrSignature identifies an invalid Ed25519 signature.
	ErrSignature = errors.New("csmssecurity: invalid signature")

	// ErrChainBroken identifies a missing or mismatched previous-record hash.
	ErrChainBroken = errors.New("csmssecurity: offline record chain is broken")

	// ErrReplay identifies a duplicate, old, or already committed offline
	// record.
	ErrReplay = errors.New("csmssecurity: replayed offline record")

	// ErrSequence identifies an unexpected offline record sequence number.
	ErrSequence = errors.New("csmssecurity: unexpected offline record sequence")

	// ErrUnknownDeviceKey identifies an offline record whose signing key is
	// not provisioned in the device key registry.
	ErrUnknownDeviceKey = errors.New("csmssecurity: unknown device signing key")

	// ErrKeyConflict identifies an attempt to bind a different key to an
	// already provisioned device.
	ErrKeyConflict = errors.New("csmssecurity: conflicting device signing key")

	// ErrReplayStore identifies a failure while loading or persisting replay
	// state.
	ErrReplayStore = errors.New("csmssecurity: replay store failure")
)
