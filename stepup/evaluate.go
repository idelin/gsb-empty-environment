package stepup

import (
	"time"
)

// Decision is the result of evaluating verified claims against a Policy.
type Decision struct {
	// Allowed is true when every policy constraint is satisfied.
	Allowed bool
	// Reasons lists every failed constraint (empty when Allowed).
	Reasons []FailureReason
	// Policy is the normalized policy used for the evaluation.
	Policy Policy
	// Claims is the evaluated credential context.
	Claims Claims
	// Now is the evaluation clock instant.
	Now time.Time
}

// Challenge builds the RFC 9470 challenge corresponding to the decision.
func (d Decision) Challenge() Challenge {
	challenge := NewChallenge(d.Policy, d.Reasons, d.Now)
	challenge.Subject = d.Claims.Subject
	return challenge
}

// Evaluate checks already-signature-verified claims against policy at now. It
// is the pure enforcement core used by the HTTP middleware and by tests.
//
// A request is challenged when the ACR is missing or below the policy floor,
// when a required AMR intersection is absent, or when auth_time is missing,
// negative/out-of-range or older than MaxAge.
func Evaluate(policy Policy, claims Claims, now time.Time) Decision {
	decision := Decision{Policy: policy, Claims: claims, Now: now}
	if err := policy.Validate(); err != nil {
		decision.Reasons = append(decision.Reasons, ReasonPolicyInvalid)
		return decision
	}
	policy = policy.normalized()
	decision.Policy = policy

	if err := claims.Validate(); err != nil {
		decision.Reasons = append(decision.Reasons, ReasonAuthTimeInvalid)
	}

	switch {
	case claims.ACR == "":
		decision.Reasons = append(decision.Reasons, ReasonACRMissing)
	case !policy.ACRSatisfied(claims.ACR):
		decision.Reasons = append(decision.Reasons, ReasonACRInsufficient)
	}

	if !policy.AMRSatisfied(claims.AMR) {
		decision.Reasons = append(decision.Reasons, ReasonAMRNotSatisfied)
	}

	switch {
	case claims.AuthTime < 0:
		// Already recorded as ReasonAuthTimeInvalid; skip time arithmetic.
	case claims.AuthTime == 0:
		decision.Reasons = append(decision.Reasons, ReasonAuthTimeMissing)
	default:
		if reason := checkAuthTimeFreshness(policy, claims.AuthTime, now); reason != "" {
			decision.Reasons = append(decision.Reasons, reason)
		}
	}

	decision.Allowed = len(decision.Reasons) == 0
	return decision
}

// checkAuthTimeFreshness returns "" when auth_time satisfies the recency and
// range checks, or the FailureReason to record. All arithmetic is ordered so
// that int64 overflow cannot wrap into a false result.
func checkAuthTimeFreshness(policy Policy, authTimeSeconds int64, now time.Time) FailureReason {
	nowSeconds := now.Unix()
	skewSeconds := int64(policy.ClockSkew / time.Second)

	if authTimeSeconds > nowSeconds {
		// authTimeSeconds is at most math.MaxInt64 and strictly greater than
		// nowSeconds (a realistic unix timestamp), so this subtraction cannot
		// overflow.
		futureOffset := authTimeSeconds - nowSeconds
		if futureOffset > skewSeconds {
			return ReasonAuthTimeInvalid
		}
		return ""
	}

	ageSeconds := nowSeconds - authTimeSeconds
	maxAgeSeconds := policy.MaxAge / time.Second
	if ageSeconds > int64(maxAgeSeconds) {
		return ReasonAuthTimeStale
	}
	return ""
}
