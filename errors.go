package prins

import (
	"errors"
	"fmt"
)

// ErrorCode identifies the security check that rejected a protected N32-f
// payload. Codes are stable and safe to expose to metrics and logs.
type ErrorCode string

const (
	CodeMalformedPayload       ErrorCode = "malformed_payload"
	CodePayloadTooLarge        ErrorCode = "payload_too_large"
	CodeUnknownContext         ErrorCode = "unknown_security_context"
	CodeContextMismatch        ErrorCode = "security_context_mismatch"
	CodeProtectionPolicy       ErrorCode = "protection_policy_violation"
	CodeIntegrityFailure       ErrorCode = "integrity_check_failed"
	CodeDecryptionFailure      ErrorCode = "decryption_failed"
	CodeUnknownIPXKey          ErrorCode = "unknown_ipx_key"
	CodeJWEHeaderInvalid       ErrorCode = "invalid_jwe_header"
	CodeJWSHeaderInvalid       ErrorCode = "invalid_jws_header"
	CodeSignatureInvalid       ErrorCode = "signature_invalid"
	CodeUnsignedModification   ErrorCode = "unsigned_modification"
	CodePolicyViolation        ErrorCode = "modification_policy_violation"
	CodeSensitiveField         ErrorCode = "sensitive_field_modified"
	CodeUnsupportedOperation   ErrorCode = "unsupported_patch_operation"
	CodeInvalidPointer         ErrorCode = "invalid_json_pointer"
	CodePatchFailure           ErrorCode = "patch_application_failed"
	CodeReplayDetected         ErrorCode = "modification_replay_detected"
	CodeSequenceOutOfWindow    ErrorCode = "sequence_out_of_window"
	CodeTooManyModifications   ErrorCode = "too_many_modifications"
	CodeTooManyPatchOperations ErrorCode = "too_many_patch_operations"
	CodeConfigurationInvalid   ErrorCode = "invalid_configuration"
)

// VerificationError is returned for every rejected payload. Detail never
// contains key material. Cause retains an underlying JSON or crypto error for
// errors.Is/errors.As checks by the host.
type VerificationError struct {
	Code   ErrorCode
	Detail string
	Cause  error
}

func (e *VerificationError) Error() string {
	if e.Detail == "" {
		return fmt.Sprintf("prins: %s", e.Code)
	}
	return fmt.Sprintf("prins: %s: %s", e.Code, e.Detail)
}

func (e *VerificationError) Unwrap() error {
	if e.Cause == nil {
		return nil
	}
	return e.Cause
}

// ErrorCodeOf returns the rejection code carried by err, or the empty code if
// err is not a VerificationError.
func ErrorCodeOf(err error) ErrorCode {
	var verificationErr *VerificationError
	if errors.As(err, &verificationErr) {
		return verificationErr.Code
	}
	return ""
}

func reject(code ErrorCode, detail string, cause error) error {
	return &VerificationError{Code: code, Detail: detail, Cause: cause}
}
