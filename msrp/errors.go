// Package msrp implements a strict, security-focused parser and chunk
// reassembly verifier for MSRP (Message Session Relay Protocol,
// RFC 4975 / RFC 4976).
//
// The package is intended for relay / gateway components that terminate
// MSRP byte streams. It provides three composable pieces:
//
//   - SessionRegistry: authenticated connection/session registration and
//     To-Path/From-Path authorization.
//   - Decoder: a streaming, length-anchored frame decoder that enforces
//     RFC 4975 section 7 framing and rejects delimiter smuggling.
//   - Reassembler: an isolated, quota-aware, conflict-detecting chunk
//     reassembly state machine with terminal blacklists.
//
// Only the Go standard library is used.
package msrp

import (
	"errors"
	"fmt"
)

// Code identifies a class of framing or protocol violation. Every decoder
// rejection is reported as a *Violation carrying one of these codes.
type Code string

const (
	// CodeTruncated means the stream ended before a complete line/frame.
	CodeTruncated Code = "truncated"
	// CodeBareLineEnding means a line was terminated by LF without CR.
	CodeBareLineEnding Code = "bare-line-ending"
	// CodeBadRequestLine means the request line shape is invalid.
	CodeBadRequestLine Code = "bad-request-line"
	// CodeBadMethod means the method is not SEND/REPORT/AUTH.
	CodeBadMethod Code = "bad-method"
	// CodeBadTID means the transaction id violates the 1..64 byte charset.
	CodeBadTID Code = "bad-transaction-id"
	// CodeBadHeader means a header line is malformed.
	CodeBadHeader Code = "bad-header"
	// CodeHeaderOrder means To-Path/From-Path are not the first two headers.
	CodeHeaderOrder Code = "header-order"
	// CodeDuplicateHeader means a critical header appears more than once.
	CodeDuplicateHeader Code = "duplicate-header"
	// CodeMissingHeader means a required header is absent.
	CodeMissingHeader Code = "missing-header"
	// CodeMissingMessageID means a SEND frame lacks Message-ID.
	CodeMissingMessageID Code = "missing-message-id"
	// CodeBadPathURI means a To-Path/From-Path value is not a valid
	// msrp:// or msrps:// URI.
	CodeBadPathURI Code = "bad-path-uri"
	// CodeBadByteRange means the Byte-Range syntax or bounds are invalid.
	CodeBadByteRange Code = "bad-byte-range"
	// CodeRangeMismatch means the delimiter-observed boundary disagrees with
	// the Byte-Range declared payload length (classic smuggling signal).
	CodeRangeMismatch Code = "range-length-mismatch"
	// CodeForgedDelimiter means a line identical to this frame's end
	// delimiter was found inside the declared payload.
	CodeForgedDelimiter Code = "forged-end-delimiter"
	// CodeBadEndLine means the end line cannot be parsed.
	CodeBadEndLine Code = "bad-end-line"
	// CodeEndTIDMismatch means the end line transaction id differs from the
	// request line transaction id.
	CodeEndTIDMismatch Code = "end-tid-mismatch"
	// CodeFrameTooLarge means a frame or declared payload exceeds a configured
	// hard cap.
	CodeFrameTooLarge Code = "frame-too-large"
)

// Violation is a fatal frame-level rejection. A Violation means the byte
// stream framing can no longer be trusted; the relay must discard the frame
// and close (or otherwise quarantine) the originating connection.
type Violation struct {
	// Code is the machine-readable violation class.
	Code Code
	// Detail is a human-readable explanation.
	Detail string
	// TID is the request transaction id when it was recoverable.
	TID string
}

func (e *Violation) Error() string {
	if e.TID != "" {
		return fmt.Sprintf("msrp: frame rejected (%s, tid=%s): %s", e.Code, e.TID, e.Detail)
	}
	return fmt.Sprintf("msrp: frame rejected (%s): %s", e.Code, e.Detail)
}

func newViolation(code Code, tid, format string, args ...any) *Violation {
	return &Violation{Code: code, TID: tid, Detail: fmt.Sprintf(format, args...)}
}

// AsViolation reports whether err is a *Violation and returns it.
func AsViolation(err error) (*Violation, bool) {
	var v *Violation
	if errors.As(err, &v) {
		return v, true
	}
	return nil, false
}

// Sentinel errors for session authorization and reassembly state transitions.
var (
	// ErrUnknownConnection is returned when a frame arrives on a connection
	// that has no authenticated session binding.
	ErrUnknownConnection = errors.New("msrp: unknown authorized connection")
	// ErrPathNotAuthorized is returned when a To-Path/From-Path session id is
	// not owned by the authenticated parties bound to the connection.
	ErrPathNotAuthorized = errors.New("msrp: path session is not authorized for this connection")
	// ErrTamperConflict is returned when overlapping chunks disagree on at
	// least one byte. The whole message is voided and blacklisted.
	ErrTamperConflict = errors.New("msrp: overlapping chunk bytes conflict; tampering suspected")
	// ErrMessageBlacklisted is returned for any late chunk targeting a
	// message already in the terminal blacklist (aborted or conflicted).
	ErrMessageBlacklisted = errors.New("msrp: message is terminal/blacklisted")
	// ErrMessageAborted is returned when a frame carries the '#' abort flag.
	ErrMessageAborted = errors.New("msrp: message aborted by continuation flag '#'")
	// ErrMessageFinalized is returned for chunks arriving after a message
	// has been fully reassembled.
	ErrMessageFinalized = errors.New("msrp: message already reassembled and finalized")
	// ErrQuotaExceeded is returned when a message exceeds the configured
	// maximum byte quota.
	ErrQuotaExceeded = errors.New("msrp: message exceeds maximum byte quota")
	// ErrTooManyMessages is returned when the concurrent incomplete message
	// limit would be exceeded.
	ErrTooManyMessages = errors.New("msrp: concurrent incomplete message limit reached")
	// ErrInvalidFrame is returned when a frame cannot be fed to the
	// reassembler (for example a '+' chunk without Byte-Range).
	ErrInvalidFrame = errors.New("msrp: invalid frame for reassembly")
)

// TerminalReason records why a message key entered the terminal blacklist.
type TerminalReason string

const (
	// TerminalAborted marks a message terminated by '#'.
	TerminalAborted TerminalReason = "aborted"
	// TerminalConflict marks a message voided after a byte conflict.
	TerminalConflict TerminalReason = "conflict"
	// TerminalQuota marks a message rejected for exceeding the byte quota.
	TerminalQuota TerminalReason = "quota"
	// TerminalCompleted marks a successfully reassembled message.
	TerminalCompleted TerminalReason = "completed"
)

// AuthError describes a session/path authorization failure.
type AuthError struct {
	// ConnID is the authorized-connection identifier.
	ConnID string
	// Direction is "connection", "To-Path" or "From-Path".
	Direction string
	// SessionID is the offending session id (empty for connection-level).
	SessionID string
	// Reason is one of ErrUnknownConnection or ErrPathNotAuthorized.
	Reason error
}

func (e *AuthError) Error() string {
	if e.Direction == "connection" {
		return fmt.Sprintf("msrp: connection %q is not registered: %v", e.ConnID, e.Reason)
	}
	return fmt.Sprintf("msrp: %s session %q on connection %q is not bound to the authenticated parties: %v",
		e.Direction, e.SessionID, e.ConnID, e.Reason)
}

// Unwrap exposes the underlying sentinel.
func (e *AuthError) Unwrap() error { return e.Reason }

// ConflictError pinpoints the first disagreeing byte of an overlap.
type ConflictError struct {
	Key      MessageKey
	Offset   int64
	Existing byte
	Incoming byte
}

func (e *ConflictError) Error() string {
	return fmt.Sprintf("msrp: byte conflict at offset %d for message %s: existing=0x%02x incoming=0x%02x",
		e.Offset, e.Key, e.Existing, e.Incoming)
}

// Unwrap returns ErrTamperConflict so errors.Is works.
func (e *ConflictError) Unwrap() error { return ErrTamperConflict }

// AbortError signals that a '#' abort frame was processed and the key is
// now blacklisted.
type AbortError struct {
	Key MessageKey
}

func (e *AbortError) Error() string {
	return fmt.Sprintf("msrp: message %s aborted via '#' and blacklisted", e.Key)
}

// Unwrap returns ErrMessageAborted.
func (e *AbortError) Unwrap() error { return ErrMessageAborted }

// BlacklistError is returned when a late chunk targets a terminal key.
type BlacklistError struct {
	Key    MessageKey
	Reason TerminalReason
}

func (e *BlacklistError) Error() string {
	return fmt.Sprintf("msrp: message %s rejected: terminal state %q", e.Key, e.Reason)
}

// Unwrap returns ErrMessageBlacklisted.
func (e *BlacklistError) Unwrap() error { return ErrMessageBlacklisted }

// QuotaError reports a quota violation and carries the limits.
type QuotaError struct {
	Key       MessageKey
	Limit     int64
	Requested int64
}

func (e *QuotaError) Error() string {
	return fmt.Sprintf("msrp: message %s requires %d bytes but quota is %d", e.Key, e.Requested, e.Limit)
}

// Unwrap returns ErrQuotaExceeded.
func (e *QuotaError) Unwrap() error { return ErrQuotaExceeded }
