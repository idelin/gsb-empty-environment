package stepup_test

import (
	"math"
	"strings"
	"testing"
	"time"

	"formal.local/w05-f5a836c0bc/stepup"
)

func TestEvaluateAllowsSufficientContext(t *testing.T) {
	policy := paymentPolicy(t)
	now := fixedBase.Add(20 * time.Second)
	claims := stepup.Claims{
		Subject:  sessionUser,
		ACR:      acrLoa3,
		AMR:      []string{"pwd", "mfa", "otp"},
		AuthTime: fixedBase.Unix() + 10,
	}

	decision := stepup.Evaluate(policy, claims, now)
	if !decision.Allowed {
		t.Fatalf("expected request allowed, got reasons %v", decision.Reasons)
	}
	if len(decision.Reasons) != 0 {
		t.Fatalf("expected no reasons, got %v", decision.Reasons)
	}
}

func TestEvaluateChallengesACRBelowFloor(t *testing.T) {
	policy := paymentPolicy(t)
	claims := stepup.Claims{
		Subject:  sessionUser,
		ACR:      acrLoa1, // below the loa2 floor
		AMR:      []string{"pwd"},
		AuthTime: fixedBase.Unix(),
	}
	decision := stepup.Evaluate(policy, claims, fixedBase)

	if decision.Allowed {
		t.Fatal("low-ACR credential must not be allowed")
	}
	if !hasReason(decision.Reasons, stepup.ReasonACRInsufficient) {
		t.Fatalf("expected ReasonACRInsufficient in %v", decision.Reasons)
	}

	challenge := decision.Challenge()
	header := challenge.HeaderValue()
	if challenge.Subject != sessionUser {
		t.Errorf("challenge subject = %q, want %q", challenge.Subject, sessionUser)
	}
	for _, fragment := range []string{
		`error="insufficient_user_authentication"`,
		`acr_values="urn:example:acr:loa1 urn:example:acr:loa2 urn:example:acr:loa3"`,
		`max_age="300"`,
	} {
		if !strings.Contains(header, fragment) {
			t.Errorf("challenge header %q missing %q", header, fragment)
		}
	}
}

func TestEvaluateRejectsUnknownAndEmptyACR(t *testing.T) {
	policy := paymentPolicy(t)

	unknown := stepup.Claims{Subject: sessionUser, ACR: "legacy-single-factor", AuthTime: fixedBase.Unix()}
	decision := stepup.Evaluate(policy, unknown, fixedBase)
	if decision.Allowed || !hasReason(decision.Reasons, stepup.ReasonACRInsufficient) {
		t.Fatalf("unknown ACR: allowed=%v reasons=%v", decision.Allowed, decision.Reasons)
	}

	empty := stepup.Claims{Subject: sessionUser, AuthTime: fixedBase.Unix()}
	decision = stepup.Evaluate(policy, empty, fixedBase)
	if decision.Allowed || !hasReason(decision.Reasons, stepup.ReasonACRMissing) {
		t.Fatalf("empty ACR: allowed=%v reasons=%v", decision.Allowed, decision.Reasons)
	}
}

func TestEvaluateMaxAgeBoundary(t *testing.T) {
	policy := mustPolicy(t, []string{"acr1", "acr2"}, "acr1", 60*time.Second)
	now := time.Unix(1_700_001_000, 0)

	atBoundary := stepup.Claims{
		Subject:  sessionUser,
		ACR:      "acr1",
		AuthTime: now.Unix() - 60, // age exactly max_age: still acceptable
	}
	if decision := stepup.Evaluate(policy, atBoundary, now); !decision.Allowed {
		t.Fatalf("age == max_age should be allowed, reasons=%v", decision.Reasons)
	}

	stale := atBoundary
	stale.AuthTime = now.Unix() - 61 // one second beyond max_age
	decision := stepup.Evaluate(policy, stale, now)
	if decision.Allowed {
		t.Fatal("auth_time older than max_age must be challenged")
	}
	if !hasReason(decision.Reasons, stepup.ReasonAuthTimeStale) {
		t.Fatalf("expected ReasonAuthTimeStale, got %v", decision.Reasons)
	}
}

func TestEvaluateMissingAuthTime(t *testing.T) {
	policy := mustPolicy(t, []string{"acr1"}, "", time.Minute)
	claims := stepup.Claims{Subject: sessionUser, ACR: "acr1"} // AuthTime zero
	decision := stepup.Evaluate(policy, claims, fixedBase)
	if decision.Allowed {
		t.Fatal("missing auth_time must be challenged when max_age is configured")
	}
	if !hasReason(decision.Reasons, stepup.ReasonAuthTimeMissing) {
		t.Fatalf("expected ReasonAuthTimeMissing, got %v", decision.Reasons)
	}
}

func TestEvaluateTamperedAuthTimeRange(t *testing.T) {
	policy := paymentPolicy(t)

	negative := stepup.Claims{Subject: sessionUser, ACR: acrLoa3, AuthTime: -1}
	decision := stepup.Evaluate(policy, negative, fixedBase)
	if decision.Allowed || !hasReason(decision.Reasons, stepup.ReasonAuthTimeInvalid) {
		t.Fatalf("negative auth_time: allowed=%v reasons=%v", decision.Allowed, decision.Reasons)
	}

	overflow := stepup.Claims{Subject: sessionUser, ACR: acrLoa3, AuthTime: math.MaxInt64}
	decision = stepup.Evaluate(policy, overflow, fixedBase)
	if decision.Allowed || !hasReason(decision.Reasons, stepup.ReasonAuthTimeInvalid) {
		t.Fatalf("MaxInt64 auth_time: allowed=%v reasons=%v", decision.Allowed, decision.Reasons)
	}
}

func TestEvaluateRequiredAMR(t *testing.T) {
	policy := mustPolicy(t, []string{"acr1", "acr2"}, "acr1", time.Minute)
	policy.RequiredAMR = []string{"mfa"}

	weakMethods := stepup.Claims{
		Subject:  sessionUser,
		ACR:      "acr2",
		AMR:      []string{"pwd", "otp"},
		AuthTime: fixedBase.Unix(),
	}
	decision := stepup.Evaluate(policy, weakMethods, fixedBase)
	if decision.Allowed || !hasReason(decision.Reasons, stepup.ReasonAMRNotSatisfied) {
		t.Fatalf("missing required AMR: allowed=%v reasons=%v", decision.Allowed, decision.Reasons)
	}

	strongMethods := weakMethods
	strongMethods.AMR = []string{"pwd", "mfa"}
	if decision := stepup.Evaluate(policy, strongMethods, fixedBase); !decision.Allowed {
		t.Fatalf("AMR intersection should pass, reasons=%v", decision.Reasons)
	}
}

func TestEvaluateInvalidPolicyDenies(t *testing.T) {
	decision := stepup.Evaluate(stepup.Policy{}, stepup.Claims{ACR: "x"}, fixedBase)
	if decision.Allowed {
		t.Fatal("invalid policy must not allow requests")
	}
	if !hasReason(decision.Reasons, stepup.ReasonPolicyInvalid) {
		t.Fatalf("expected ReasonPolicyInvalid, got %v", decision.Reasons)
	}
}
