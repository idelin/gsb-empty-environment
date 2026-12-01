package bgpsec

import (
	"errors"
	"fmt"
)

// RejectCode is a stable machine-readable reason why an UPDATE was rejected.
type RejectCode string

const (
	// CodeParseUpdate means the raw BGP UPDATE frame could not be parsed.
	CodeParseUpdate RejectCode = "parse_update"
	// CodeMixedPath means an UPDATE carried both AS_PATH (type 2) and
	// BGPsec_Path (type 33), which RFC 8205 forbids.
	CodeMixedPath RejectCode = "mixed_aspath_bgpsec"
	// CodeCountMismatch means a Signature_Block does not contain exactly one
	// Signature_Segment per Secure_Path segment.
	CodeCountMismatch RejectCode = "signature_count_mismatch"
	// CodeMalformedBGPsec means the BGPsec_Path value violates its wire grammar.
	CodeMalformedBGPsec RejectCode = "malformed_bgpsec_path"
	// CodeNoPrefix means a BGPsec UPDATE does not carry exactly one NLRI prefix.
	CodeNoPrefix RejectCode = "no_nlri_prefix"
	// CodeZeroPCount means the most-recently added Secure_Path segment has
	// pCount == 0 from a peer that is not an authorized route server.
	CodeZeroPCount RejectCode = "zero_pcount_unauthorized"
	// CodeInvalidFlags means a Secure_Path Segment carries undefined flag bits.
	CodeInvalidFlags RejectCode = "invalid_segment_flags"
	// CodeConfedFlag means a Confed_Segment flag was seen on a path received
	// from a peer outside the local AS confederation.
	CodeConfedFlag RejectCode = "confed_flag_boundary_violation"
	// CodeASLoop means the Secure_Path repeats an ASN or contains the local AS.
	CodeASLoop RejectCode = "as_loop"
	// CodeUnknownAlgo means a Signature_Block uses an unsupported algorithm suite.
	CodeUnknownAlgo RejectCode = "unknown_algorithm_suite"
	// CodeNoKey means no P-256 public key is registered for a Signature_Segment SKI.
	CodeNoKey RejectCode = "no_key_for_ski"
	// CodeBadSignature means an ECDSA signature did not verify.
	CodeBadSignature RejectCode = "bad_signature"
	// CodeROAInvalid means RPKI ROA validation classified the route as Invalid.
	CodeROAInvalid RejectCode = "roa_invalid"
	// CodeDowngrade means a known BGPsec peer stripped BGPsec_Path and fell
	// back to an unsigned AS_PATH while strict mode is enabled.
	CodeDowngrade RejectCode = "bgpsec_downgrade"
	// CodeConfig means the verifier options are incomplete.
	CodeConfig RejectCode = "verifier_config"
	// CodeROAParse means a DER ROA object could not be parsed.
	CodeROAParse RejectCode = "roa_parse"
)

// RejectError describes a policy/cryptographic rejection. Hop is the zero-based
// Secure_Path/Signature_Segment index involved, or -1 when not hop-specific.
type RejectError struct {
	Code RejectCode
	Hop  int
	Err  error
}

func (e *RejectError) Error() string {
	if e.Hop >= 0 {
		return fmt.Sprintf("bgpsec: rejected (%s) at hop %d: %v", e.Code, e.Hop, e.Err)
	}
	return fmt.Sprintf("bgpsec: rejected (%s): %v", e.Code, e.Err)
}

// Unwrap exposes the underlying error for errors.Is/As.
func (e *RejectError) Unwrap() error { return e.Err }

// CodeFromError extracts the RejectCode from an error, or "" if none.
func CodeFromError(err error) RejectCode {
	var re *RejectError
	if errors.As(err, &re) {
		return re.Code
	}
	return ""
}

func rejectf(code RejectCode, format string, args ...any) *RejectError {
	return &RejectError{Code: code, Hop: -1, Err: fmt.Errorf(format, args...)}
}

func rejectHopf(code RejectCode, hop int, format string, args ...any) *RejectError {
	return &RejectError{Code: code, Hop: hop, Err: fmt.Errorf(format, args...)}
}
