package pac

import (
	"errors"
	"fmt"
)

// Sentinel errors allow callers and tests to classify rejection reasons with
// errors.Is. Every rejection returned by the package wraps one of these.
var (
	ErrTruncated        = errors.New("pac: truncated PACTYPE or PAC_INFO_BUFFER directory")
	ErrBadVersion       = errors.New("pac: unsupported PACTYPE Version (must be 0)")
	ErrBadAlignment     = errors.New("pac: PAC_INFO_BUFFER Offset is not 8-byte aligned")
	ErrBufferOutOfRange = errors.New("pac: buffer extent lies outside the raw PAC")
	ErrBufferOverlap    = errors.New("pac: PAC_INFO_BUFFER ranges overlap")
	ErrDuplicateBuffer  = errors.New("pac: duplicate critical buffer type")
	ErrMissingBuffer    = errors.New("pac: required PAC buffer is absent")

	ErrBadSignature    = errors.New("pac: malformed PAC_SIGNATURE_DATA")
	ErrUnsupportedSig  = errors.New("pac: unsupported PAC signature type")
	ErrBadKeyLength    = errors.New("pac: key length does not match signature type")
	ErrServerSignature = errors.New("pac: PAC_SERVER_CHECKSUM service signature verification failed")
	ErrKDCSignature    = errors.New("pac: PAC_PRIVSVR_CHECKSUM KDC signature verification failed")

	ErrLogonInfo  = errors.New("pac: malformed LOGON_INFO / KERB_VALIDATION_INFO")
	ErrClientInfo = errors.New("pac: malformed PAC_CLIENT_INFO")
	ErrAttributes = errors.New("pac: malformed PAC_ATTRIBUTES_INFO")
	ErrSID        = errors.New("pac: malformed Windows SID")

	ErrPrincipalBind = errors.New("pac: PAC principal identity is not consistent with ticket context")
	ErrAuthTimeBind  = errors.New("pac: PAC_CLIENT_INFO ClientId is not consistent with ticket authtime")

	ErrSIDFilter       = errors.New("pac: SID rejected by cross-domain filtering policy")
	ErrUntrustedPrefix = errors.New("pac: SID domain prefix is not in the trusted set")
	ErrPrivilegedRID   = errors.New("pac: privileged well-known RID injected via extra/resource SID list")
)

// Violation is the structured rejection returned by the high-level Verify
// entry point. Reason wraps a sentinel error so errors.Is works across the
// whole classification chain.
type Violation struct {
	// Code is a stable machine-readable rejection code.
	Code string
	// Reason is the underlying sentinel error (may wrap further detail).
	Reason error
	// Detail is a human-readable explanation.
	Detail string
}

func (v *Violation) Error() string {
	if v == nil {
		return "pac: verification violation"
	}
	if v.Detail != "" {
		return fmt.Sprintf("pac: [%s] %s", v.Code, v.Detail)
	}
	return fmt.Sprintf("pac: [%s] %v", v.Code, v.Reason)
}

// Unwrap exposes the sentinel chain.
func (v *Violation) Unwrap() error { return v.Reason }

func newViolation(code string, reason error, format string, args ...any) error {
	return &Violation{
		Code:   code,
		Reason: reason,
		Detail: fmt.Sprintf(format, args...),
	}
}
