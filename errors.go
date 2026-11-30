package tls13

import (
	"errors"
	"fmt"
)

// Alert is a TLS 1.3 alert description (RFC 8446, Section 6).
type Alert uint8

const (
	AlertUnexpectedMessage Alert = 10
	AlertBadRecordMAC      Alert = 20
	AlertRecordOverflow    Alert = 22
	AlertDecodeError       Alert = 50
	AlertDecryptError      Alert = 51
	AlertIllegalParameter  Alert = 47
	AlertInternalError     Alert = 80
)

// ProtocolError associates an error with the alert that should be sent to the
// peer. Errors returned by this package wrap one of the sentinel errors below.
type ProtocolError struct {
	Alert  Alert
	Reason string
	Err    error
}

func (e *ProtocolError) Error() string {
	if e.Reason == "" {
		return fmt.Sprintf("tls13: %s", e.Err)
	}
	return fmt.Sprintf("tls13: %s: %s", e.Err, e.Reason)
}

func (e *ProtocolError) Unwrap() error { return e.Err }

var (
	ErrUnexpectedMessage        = errors.New("unexpected_message")
	ErrBadRecordMAC             = errors.New("bad_record_mac")
	ErrRecordOverflow           = errors.New("record_overflow")
	ErrDecodeError              = errors.New("decode_error")
	ErrDecryption               = errors.New("decryption failed")
	ErrIllegalParameter         = errors.New("illegal_parameter")
	ErrInvalidCipherSuite       = errors.New("unsupported cipher suite")
	ErrInvalidLength            = errors.New("invalid length")
	ErrSequenceExhausted        = errors.New("record sequence number exhausted")
	ErrKeyUnavailable           = errors.New("traffic key unavailable")
	ErrFinishedVerification     = errors.New("finished verify_data mismatch")
	ErrUnexpectedHandshake      = errors.New("unexpected handshake message")
	ErrHandshakeState           = errors.New("invalid handshake state")
	ErrControlRecordPending     = errors.New("a key update response is pending")
	ErrInvalidKeyUpdate         = errors.New("invalid KeyUpdate message")
	ErrChangeCipherSpec         = errors.New("unexpected ChangeCipherSpec")
	ErrTrafficSecretLength      = errors.New("traffic secret has wrong length")
	ErrInvalidContentType       = errors.New("invalid content type")
	ErrHandshakeMessageTooLarge = errors.New("handshake message too large")
)

func protocolError(alert Alert, sentinel error, format string, args ...any) error {
	return &ProtocolError{
		Alert:  alert,
		Reason: fmt.Sprintf(format, args...),
		Err:    sentinel,
	}
}
