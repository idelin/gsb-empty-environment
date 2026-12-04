package stepup

import (
	"fmt"
	"time"
)

// VerifyStepUp validates a credential presented after the client completed
// step-up re-authentication, against the Challenge that initiated the flow.
//
// It enforces the payment-server anti-replay/session-binding rules in order:
//
//  1. auth_time is structurally valid (negative/overflow rejected);
//  2. sub equals the original session bound to the challenge (no cross-account
//     switch);
//  3. auth_time is strictly greater than the challenge IssuedAt baseline (no
//     old-credential or same-second replay);
//  4. acr is a known ladder value at or above the policy floor (no downgrade);
//  5. amr satisfies an optional method policy and auth_time is within MaxAge.
//
// The returned error wraps one of the package sentinel errors, so callers can
// use errors.Is to classify the rejection. A nil error means the step-up
// credential is valid.
func VerifyStepUp(policy Policy, challenge Challenge, fresh Claims, now time.Time) error {
	if err := policy.Validate(); err != nil {
		return fmt.Errorf("%w: %v", ErrInvalidPolicy, err)
	}
	policy = policy.normalized()

	if err := fresh.Validate(); err != nil {
		return err
	}

	if fresh.Subject != challenge.Subject {
		return violation(ReasonSubMismatch, ErrSubMismatch,
			fmt.Sprintf("challenge bound sub=%q but credential sub=%q", challenge.Subject, fresh.Subject))
	}

	if fresh.AuthTime == 0 {
		return violation(ReasonAuthTimeMissing, ErrAuthTimeMissing,
			"fresh step-up credential does not carry auth_time")
	}

	baselineSeconds := challenge.IssuedAt.Unix()
	if fresh.AuthTime <= baselineSeconds {
		return violation(ReasonReplayed, ErrReplayed,
			fmt.Sprintf("fresh auth_time=%d is not strictly greater than challenge baseline=%d",
				fresh.AuthTime, baselineSeconds))
	}

	if fresh.ACR == "" || !policy.ACRSatisfied(fresh.ACR) {
		return violation(ReasonACRInsufficient, ErrACRInsufficient,
			fmt.Sprintf("acr=%q does not meet floor %q", fresh.ACR, policy.MinACR))
	}

	if !policy.AMRSatisfied(fresh.AMR) {
		return violation(ReasonAMRNotSatisfied, ErrAMRNotSatisfied,
			fmt.Sprintf("amr=%v does not include any required method %v", fresh.AMR, policy.RequiredAMR))
	}

	switch reason := checkAuthTimeFreshness(policy, fresh.AuthTime, now); reason {
	case ReasonAuthTimeStale:
		return violation(reason, ErrAuthTimeStale,
			fmt.Sprintf("auth_time=%d is older than max_age=%s at now=%s",
				fresh.AuthTime, policy.MaxAge, now.Format(time.RFC3339)))
	case ReasonAuthTimeInvalid:
		return violation(reason, ErrAuthTimeInvalid,
			fmt.Sprintf("auth_time=%d is implausibly far in the future at now=%s",
				fresh.AuthTime, now.Format(time.RFC3339)))
	}

	return nil
}
