package bgpsec

import "errors"

// Sentinel errors returned by the parser and the validation engine.
var (
	// ErrTruncatedMessage means the input does not contain enough bytes for the
	// declared structure.
	ErrTruncatedMessage = errors.New("bgpsec: message truncated")
	// ErrBadMarker means the 16-octet BGP marker is not all 0xFF.
	ErrBadMarker = errors.New("bgpsec: invalid BGP marker")
	// ErrBadLength means the BGP Length field is outside 19..4096.
	ErrBadLength = errors.New("bgpsec: invalid BGP message length")
	// ErrBadType means the BGP Type field is not 2 (UPDATE).
	ErrBadType = errors.New("bgpsec: not an UPDATE message (type != 2)")
	// ErrLengthMismatch means on-wire lengths do not conserve against the
	// actual payload (header length, withdrawn length or attribute area).
	ErrLengthMismatch = errors.New("bgpsec: declared payload length does not match actual bytes")
	// ErrAttributeOverflow means a path attribute (or the Total Path Attribute
	// Length area) reads past the end of its enclosing buffer.
	ErrAttributeOverflow = errors.New("bgpsec: path attribute length exceeds attribute area")
	// ErrMalformedAttribute means an attribute value fails its structural
	// validation, including reserved flag bits and smuggling attempts.
	ErrMalformedAttribute = errors.New("bgpsec: malformed path attribute")
	// ErrDuplicateAttribute means a single-valued recognized attribute appears
	// more than once (RFC 7606).
	ErrDuplicateAttribute = errors.New("bgpsec: duplicate single-valued path attribute")
	// ErrFlagMismatch means the Optional/Transitive/Partial/Extended-Length
	// flag bits conflict with the attribute type definition.
	ErrFlagMismatch = errors.New("bgpsec: path attribute flag bits conflict with attribute type")
	// ErrUnknownAttribute means a well-known (non-optional) attribute type is
	// unrecognized, which RFC 4271 forbids.
	ErrUnknownAttribute = errors.New("bgpsec: unrecognized well-known path attribute")
	// ErrBadPrefix means a prefix has an illegal mask length or a truncated
	// or otherwise invalid encoding.
	ErrBadPrefix = errors.New("bgpsec: invalid prefix encoding or mask length")
	// ErrBadASPath means an AS_PATH / AS4_PATH segment is malformed.
	ErrBadASPath = errors.New("bgpsec: malformed AS_PATH / AS4_PATH segment")
	// ErrASLoop means the local AS number appears in the effective AS_PATH.
	ErrASLoop = errors.New("bgpsec: local AS number loop detected in AS_PATH")
	// ErrASSetRejected means an AS_SET segment was blocked by policy.
	ErrASSetRejected = errors.New("bgpsec: AS_SET segment rejected by policy")
	// ErrBadROA means a ROA record has an invalid prefix or maxLength.
	ErrBadROA = errors.New("bgpsec: invalid ROA record")
)

// Notice carries non-fatal RFC 7606 handling information, such as an
// unrecognized optional transitive attribute that was skipped.
type Notice struct {
	Code string
	Attr uint8
	Msg  string
}
