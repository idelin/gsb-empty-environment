package rtr

import "fmt"

// ErrorCode is the 16-bit Error Report code defined by RFC 8210.
type ErrorCode uint16

const (
	CodeCorruptData                ErrorCode = 0
	CodeInternalError              ErrorCode = 1
	CodeNoDataAvailable            ErrorCode = 2
	CodeInvalidRequest             ErrorCode = 3
	CodeUnsupportedProtocolVersion ErrorCode = 4
	CodeUnsupportedPDUType         ErrorCode = 5
	CodeWithdrawalUnknown          ErrorCode = 6
	CodeDuplicateAnnouncement      ErrorCode = 7
	CodeUnexpectedProtocolVersion  ErrorCode = 8
)

// Short aliases for the RFC 8210 error codes.
const (
	CorruptData                = CodeCorruptData
	InternalError              = CodeInternalError
	NoDataAvailable            = CodeNoDataAvailable
	InvalidRequest             = CodeInvalidRequest
	UnsupportedProtocolVersion = CodeUnsupportedProtocolVersion
	UnsupportedPDUType         = CodeUnsupportedPDUType
	WithdrawalUnknown          = CodeWithdrawalUnknown
	DuplicateAnnouncement      = CodeDuplicateAnnouncement
	UnexpectedProtocolVersion  = CodeUnexpectedProtocolVersion
)

func (c ErrorCode) String() string {
	switch c {
	case CodeCorruptData:
		return "Corrupt Data"
	case CodeInternalError:
		return "Internal Error"
	case CodeNoDataAvailable:
		return "No Data Available"
	case CodeInvalidRequest:
		return "Invalid Request"
	case CodeUnsupportedProtocolVersion:
		return "Unsupported Protocol Version"
	case CodeUnsupportedPDUType:
		return "Unsupported PDU Type"
	case CodeWithdrawalUnknown:
		return "Withdrawal of Unknown Record"
	case CodeDuplicateAnnouncement:
		return "Duplicate Announcement Received"
	case CodeUnexpectedProtocolVersion:
		return "Unexpected Protocol Version"
	default:
		return fmt.Sprintf("Error Code %d", uint16(c))
	}
}

// ProtocolError is an RTR protocol error carrying the RFC 8210 error code.
type ProtocolError struct {
	Code    ErrorCode
	Message string
}

func (e *ProtocolError) Error() string {
	if e == nil {
		return "<nil>"
	}
	if e.Message == "" {
		return "rtr: " + e.Code.String()
	}
	return "rtr: " + e.Code.String() + ": " + e.Message
}

// Is allows errors.Is(err, ErrCorruptData) style checks against errors that
// carry the same RTR error code.
func (e *ProtocolError) Is(target error) bool {
	t, ok := target.(*ProtocolError)
	if !ok || t == nil || e == nil {
		return false
	}
	return e.Code == t.Code
}

var (
	// ErrCorruptData is returned for malformed PDUs and for transactions that
	// contain a duplicate announcement or an unknown withdrawal.
	ErrCorruptData = &ProtocolError{Code: CodeCorruptData}
	// ErrUnsupportedProtocolVersion is returned for unknown protocol versions.
	ErrUnsupportedProtocolVersion = &ProtocolError{Code: CodeUnsupportedProtocolVersion}
	// ErrUnsupportedPDUType is returned for unknown PDU types.
	ErrUnsupportedPDUType = &ProtocolError{Code: CodeUnsupportedPDUType}
)

func corruptf(format string, args ...any) *ProtocolError {
	return &ProtocolError{Code: CodeCorruptData, Message: fmt.Sprintf(format, args...)}
}

// RemoteError represents an Error Report received from a cache.
type RemoteError struct {
	Code ErrorCode
	Text string
}

func (e *RemoteError) Error() string {
	if e == nil {
		return "<nil>"
	}
	if e.Text == "" {
		return "rtr: remote error: " + e.Code.String()
	}
	return "rtr: remote error: " + e.Code.String() + ": " + e.Text
}
