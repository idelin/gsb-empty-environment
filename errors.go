package edhoc

import (
	"errors"
	"fmt"
)

var (
	ErrMalformedCBOR         = errors.New("malformed CBOR")
	ErrNonCanonicalCBOR      = errors.New("non-canonical CBOR")
	ErrUnsupportedSuite      = errors.New("unsupported cipher suite")
	ErrSuiteDowngrade        = errors.New("cipher-suite negotiation would downgrade policy")
	ErrUnsupportedMethod     = errors.New("unsupported EDHOC method")
	ErrCriticalEAD           = errors.New("unsupported critical EAD")
	ErrCredentialBinding     = errors.New("credential identifier binding failed")
	ErrTranscriptMismatch    = errors.New("transcript hash mismatch")
	ErrAuthentication        = errors.New("EDHOC authentication failed")
	ErrState                 = errors.New("invalid EDHOC state transition")
	ErrConnectionIDCollision = errors.New("connection identifier collision")
	ErrMessageTooLarge       = errors.New("EDHOC message exceeds policy limit")
	ErrReplay                = errors.New("replayed or out-of-order EDHOC message")
	ErrInvalidMessage        = errors.New("invalid EDHOC message")
)

// Standard EDHOC error codes (RFC 9528 Section 6).
const (
	EDHOCErrorUnspecified       = 1
	EDHOCErrorWrongSuite        = 2
	EDHOCErrorUnknownCredential = 3
)

// ProtocolError is a typed protocol failure. Code follows the EDHOC error
// registry when the failure can be represented on the wire.
type ProtocolError struct {
	Code int
	Info string
	Err  error
}

func (e *ProtocolError) Error() string {
	if e == nil {
		return "<nil>"
	}
	if e.Info != "" {
		return fmt.Sprintf("edhoc protocol error %d: %s", e.Code, e.Info)
	}
	if e.Err != nil {
		return fmt.Sprintf("edhoc protocol error %d: %v", e.Code, e.Err)
	}
	return fmt.Sprintf("edhoc protocol error %d", e.Code)
}

func (e *ProtocolError) Unwrap() error {
	if e == nil {
		return nil
	}
	return e.Err
}

func protocolError(code int, sentinel error, format string, args ...any) error {
	return &ProtocolError{Code: code, Info: fmt.Sprintf(format, args...), Err: sentinel}
}
