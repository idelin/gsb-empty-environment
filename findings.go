package mailauth

import "fmt"

// Severity describes how a finding affects trust in a message.
type Severity string

const (
	SeverityInfo     Severity = "info"
	SeverityWarning  Severity = "warning"
	SeverityCritical Severity = "critical"
)

// Finding is a stable, machine-readable diagnostic. Code values are intended
// for gateway policy decisions and audit logs.
type Finding struct {
	Code        string   `json:"code"`
	Severity    Severity `json:"severity"`
	HeaderIndex int      `json:"header_index,omitempty"`
	HeaderName  string   `json:"header_name,omitempty"`
	Message     string   `json:"message"`
}

func finding(code string, severity Severity, headerIndex int, headerName, message string) Finding {
	return Finding{
		Code:        code,
		Severity:    severity,
		HeaderIndex: headerIndex,
		HeaderName:  headerName,
		Message:     message,
	}
}

func (f Finding) String() string {
	if f.HeaderName != "" {
		return fmt.Sprintf("%s [%s:%d]: %s", f.Code, f.HeaderName, f.HeaderIndex, f.Message)
	}
	return fmt.Sprintf("%s: %s", f.Code, f.Message)
}

// Diagnostic codes shared by the parser, DKIM verifier, and DMARC engine.
const (
	CodeMalformedMessage           = "MALFORMED_MESSAGE"
	CodeBareLFInHeader             = "BARE_LF_IN_HEADER"
	CodeInvalidHeaderName          = "INVALID_HEADER_NAME"
	CodeMissingFromHeader          = "MISSING_FROM_HEADER"
	CodeDuplicateFromHeader        = "DUPLICATE_FROM_HEADER"
	CodeMultipleFromAddresses      = "MULTIPLE_FROM_ADDRESSES"
	CodeInvalidFromHeader          = "INVALID_FROM_HEADER"
	CodeFromDisplayNameConfusion   = "FROM_DISPLAY_NAME_CONFUSION"
	CodeFromCommentConfusion       = "FROM_COMMENT_CONFUSION"
	CodeDuplicateSingletonHeader   = "DUPLICATE_SINGLETON_HEADER"
	CodeHeaderOversigningAttack    = "HEADER_OVERSIGNING_ATTACK"
	CodeUnsignedDuplicateFrom      = "UNSIGNED_DUPLICATE_FROM"
	CodeUnsignedDuplicateSubject   = "UNSIGNED_DUPLICATE_SUBJECT"
	CodeUnsignedDuplicateSender    = "UNSIGNED_DUPLICATE_SENDER"
	CodeUnsignedDuplicateReplyTo   = "UNSIGNED_DUPLICATE_REPLY_TO"
	CodeDKIMParseError             = "DKIM_PARSE_ERROR"
	CodeDKIMMissingRequiredTag     = "DKIM_MISSING_REQUIRED_TAG"
	CodeDKIMDuplicateTag           = "DKIM_DUPLICATE_TAG"
	CodeDKIMUnsupportedVersion     = "DKIM_UNSUPPORTED_VERSION"
	CodeDKIMWeakAlgorithm          = "DKIM_WEAK_ALGORITHM"
	CodeDKIMUnsupportedAlgorithm   = "DKIM_UNSUPPORTED_ALGORITHM"
	CodeDKIMUnsupportedCanon       = "DKIM_UNSUPPORTED_CANONICALIZATION"
	CodeDKIMFromNotSigned          = "DKIM_FROM_NOT_SIGNED"
	CodeDKIMExpired                = "DKIM_SIGNATURE_EXPIRED"
	CodeDKIMInvalidTimestamp       = "DKIM_INVALID_TIMESTAMP"
	CodeDKIMInvalidBodyLength      = "DKIM_INVALID_BODY_LENGTH"
	CodeDKIMBodyHashMismatch       = "DKIM_BODY_HASH_MISMATCH"
	CodeDKIMBodyHashInvalid        = "DKIM_BODY_HASH_INVALID"
	CodeDKIMSignatureInvalid       = "DKIM_SIGNATURE_INVALID"
	CodeDKIMMissingSignedHeader    = "DKIM_MISSING_SIGNED_HEADER"
	CodeDKIMKeyUnavailable         = "DKIM_KEY_UNAVAILABLE"
	CodeDKIMSignatureFieldMissing  = "DKIM_SIGNATURE_FIELD_MISSING"
	CodeBodyLengthTruncationAttack = "BODY_LENGTH_TRUNCATION_ATTACK"
	CodeDMARCParseError            = "DMARC_PARSE_ERROR"
	CodeDMARCRecordMissing         = "DMARC_RECORD_MISSING"
	CodeDMARCNoAlignment           = "DMARC_NO_ALIGNMENT"
	CodeDMARCSPFAligned            = "DMARC_SPF_ALIGNED"
	CodeDMARCDKIMAligned           = "DMARC_DKIM_ALIGNED"
	CodeDMARCPolicyApplied         = "DMARC_POLICY_APPLIED"
	CodeFinalRejectDueToAttack     = "FINAL_REJECT_DUE_TO_ATTACK"
	CodeInvalidDMARCDomain         = "INVALID_DMARC_DOMAIN"
	CodeHeaderAuditPass            = "HEADER_AUDIT_PASS"
	CodeDMARCPass                  = "DMARC_PASS"
)
