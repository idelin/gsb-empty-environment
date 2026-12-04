package stepup

import "errors"

// RFC 9470 challenge constants.
const (
	// SchemeBearer is the RFC 6750 authentication scheme extended by RFC 9470.
	SchemeBearer = "Bearer"

	// ErrorInsufficientUserAuthentication is the RFC 9470 §3 error code
	// returned when the current authentication context does not meet policy.
	ErrorInsufficientUserAuthentication = "insufficient_user_authentication"
)

// FailureReason is the machine-readable reason a request was challenged or a
// step-up credential was rejected.
type FailureReason string

const (
	ReasonPolicyInvalid    FailureReason = "policy_invalid"
	ReasonIdentityMissing  FailureReason = "identity_missing"
	ReasonACRMissing       FailureReason = "acr_missing"
	ReasonACRInsufficient  FailureReason = "acr_insufficient"
	ReasonAMRNotSatisfied  FailureReason = "amr_not_satisfied"
	ReasonAuthTimeMissing  FailureReason = "auth_time_missing"
	ReasonAuthTimeInvalid  FailureReason = "auth_time_invalid"
	ReasonAuthTimeStale    FailureReason = "auth_time_stale"
	ReasonSubMismatch      FailureReason = "sub_mismatch"
	ReasonReplayed         FailureReason = "credential_replayed"
	ReasonChallengeExpired FailureReason = "challenge_expired"
	ReasonTicketNotFound   FailureReason = "ticket_not_found"
	ReasonTicketConsumed   FailureReason = "ticket_consumed"
)

// Sentinel errors allow callers and tests to classify failures with errors.Is.
var (
	ErrInvalidPolicy    = errors.New("stepup: invalid step-up policy")
	ErrIdentityMissing  = errors.New("stepup: no verified identity claims in request context")
	ErrACRInsufficient  = errors.New("stepup: acr does not satisfy the required authentication level")
	ErrAMRNotSatisfied  = errors.New("stepup: amr does not contain a required authentication method")
	ErrAuthTimeMissing  = errors.New("stepup: auth_time claim is absent")
	ErrAuthTimeInvalid  = errors.New("stepup: auth_time is negative or out of int64 range")
	ErrAuthTimeStale    = errors.New("stepup: auth_time is older than policy max_age")
	ErrSubMismatch      = errors.New("stepup: subject (sub) does not match the original session")
	ErrReplayed         = errors.New("stepup: credential auth_time is not strictly newer than the challenge baseline (replay)")
	ErrChallengeExpired = errors.New("stepup: step-up challenge ticket has expired")
	ErrTicketNotFound   = errors.New("stepup: unknown step-up challenge ticket")
	ErrTicketConsumed   = errors.New("stepup: step-up challenge ticket has already been consumed")
)

// Violation pairs a sentinel error with the machine-readable reason and an
// optional human-readable detail. Its Unwrap method preserves errors.Is
// classification against the sentinel errors above.
type Violation struct {
	Reason FailureReason
	Err    error
	Detail string
}

func (v *Violation) Error() string {
	if v.Detail != "" {
		return v.Err.Error() + ": " + v.Detail
	}
	return v.Err.Error()
}

// Unwrap exposes the underlying sentinel error.
func (v *Violation) Unwrap() error { return v.Err }

func violation(reason FailureReason, sentinel error, detail string) error {
	return &Violation{Reason: reason, Err: sentinel, Detail: detail}
}

// ReasonOf extracts the FailureReason from a Violation, or returns "".
func ReasonOf(err error) FailureReason {
	var violationErr *Violation
	if errors.As(err, &violationErr) {
		return violationErr.Reason
	}
	return ""
}
