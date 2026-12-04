package stepup_test

import (
	"errors"
	"math"
	"testing"
	"time"

	"formal.local/w05-f5a836c0bc/stepup"
)

func stepUpChallenge(policy stepup.Policy, subject string, issuedAt time.Time) stepup.Challenge {
	challenge := stepup.NewChallenge(policy, []stepup.FailureReason{stepup.ReasonACRInsufficient}, issuedAt)
	challenge.Subject = subject
	return challenge
}

// TestVerifyStepUpUpgradePass covers the happy path: the client completes
// step-up re-authentication and presents a stronger, freshly authenticated
// credential bound to the same session.
func TestVerifyStepUpUpgradePass(t *testing.T) {
	policy := paymentPolicy(t)
	challenge := stepUpChallenge(policy, sessionUser, fixedBase)
	now := fixedBase.Add(2 * time.Second)

	fresh := stepup.Claims{
		Subject:  sessionUser,
		ACR:      acrLoa3, // strongest ladder level
		AMR:      []string{"pwd", "mfa", "otp"},
		AuthTime: fixedBase.Unix() + 1, // strictly after the challenge baseline
	}
	if err := stepup.VerifyStepUp(policy, challenge, fresh, now); err != nil {
		t.Fatalf("loa3 step-up credential should pass: %v", err)
	}

	// The floor level (loa2) also satisfies the target lower bound.
	fresh.ACR = acrLoa2
	if err := stepup.VerifyStepUp(policy, challenge, fresh, now); err != nil {
		t.Fatalf("floor-level loa2 credential should pass: %v", err)
	}

	// A credential authenticated exactly one second after issuance but at the
	// floor with the optional AMR policy disabled is the canonical upgrade.
}

// TestVerifyStepUpOldCredentialReplay proves the original credential (or any
// credential whose auth_time is not strictly newer than the challenge
// baseline) is rejected as replay, regardless of its ACR.
func TestVerifyStepUpOldCredentialReplay(t *testing.T) {
	policy := paymentPolicy(t)
	challenge := stepUpChallenge(policy, sessionUser, fixedBase)
	now := fixedBase.Add(2 * time.Second)

	oldCredential := stepup.Claims{
		Subject:  sessionUser,
		ACR:      acrLoa1,
		AMR:      []string{"pwd"},
		AuthTime: fixedBase.Unix() - 100, // the pre-challenge authentication event
	}
	err := stepup.VerifyStepUp(policy, challenge, oldCredential, now)
	if !errors.Is(err, stepup.ErrReplayed) {
		t.Fatalf("old credential error = %v, want errors.Is ErrReplayed", err)
	}
	if reason := stepup.ReasonOf(err); reason != stepup.ReasonReplayed {
		t.Fatalf("ReasonOf = %q, want %q", reason, stepup.ReasonReplayed)
	}

	// Same-second timestamp as the challenge baseline is not "strictly
	// greater" and must be rejected.
	sameBaseline := oldCredential
	sameBaseline.AuthTime = fixedBase.Unix()
	if err := stepup.VerifyStepUp(policy, challenge, sameBaseline, now); !errors.Is(err, stepup.ErrReplayed) {
		t.Fatalf("same-baseline credential error = %v, want ErrReplayed", err)
	}

	// Replay protection must hold even if the replayed token claims a strong
	// ACR: an old auth_time cannot be upgraded by re-signing... (claims are
	// already verified; the baseline check is the anti-replay anchor).
	oldButStrong := stepup.Claims{
		Subject:  sessionUser,
		ACR:      acrLoa3,
		AMR:      []string{"mfa"},
		AuthTime: fixedBase.Unix() - 5,
	}
	if err := stepup.VerifyStepUp(policy, challenge, oldButStrong, now); !errors.Is(err, stepup.ErrReplayed) {
		t.Fatalf("strong-ACR but stale auth_time error = %v, want ErrReplayed", err)
	}
}

// TestVerifyStepUpDowngradeBlocked covers ACR downgrade bypass attempts: a
// freshly authenticated, same-session credential whose ACR sits below the
// policy floor (or is an unlisted weaker class) must be rejected.
func TestVerifyStepUpDowngradeBlocked(t *testing.T) {
	policy := paymentPolicy(t) // floor = loa2
	challenge := stepUpChallenge(policy, sessionUser, fixedBase)
	now := fixedBase.Add(2 * time.Second)

	downgraded := stepup.Claims{
		Subject:  sessionUser,
		ACR:      acrLoa1, // in ladder but below the loa2 floor
		AMR:      []string{"pwd", "mfa"},
		AuthTime: fixedBase.Unix() + 1, // fresh and newer than baseline
	}
	err := stepup.VerifyStepUp(policy, challenge, downgraded, now)
	if !errors.Is(err, stepup.ErrACRInsufficient) {
		t.Fatalf("downgraded ACR error = %v, want ErrACRInsufficient", err)
	}
	if reason := stepup.ReasonOf(err); reason != stepup.ReasonACRInsufficient {
		t.Fatalf("ReasonOf = %q, want %q", reason, stepup.ReasonACRInsufficient)
	}

	unlistedWeak := downgraded
	unlistedWeak.ACR = "urn:example:acr:legacy-single-factor"
	if err := stepup.VerifyStepUp(policy, challenge, unlistedWeak, now); !errors.Is(err, stepup.ErrACRInsufficient) {
		t.Fatalf("unlisted weak ACR error = %v, want ErrACRInsufficient", err)
	}

	missingACR := downgraded
	missingACR.ACR = ""
	if err := stepup.VerifyStepUp(policy, challenge, missingACR, now); !errors.Is(err, stepup.ErrACRInsufficient) {
		t.Fatalf("missing ACR error = %v, want ErrACRInsufficient", err)
	}
}

// TestVerifyStepUpCrossAccount covers session binding: the fresh credential
// must carry the same sub as the session that received the challenge.
func TestVerifyStepUpCrossAccount(t *testing.T) {
	policy := paymentPolicy(t)
	challenge := stepUpChallenge(policy, sessionUser, fixedBase)
	now := fixedBase.Add(2 * time.Second)

	attacker := stepup.Claims{
		Subject:  "user-999", // different account
		ACR:      acrLoa3,
		AMR:      []string{"mfa"},
		AuthTime: fixedBase.Unix() + 1,
	}
	err := stepup.VerifyStepUp(policy, challenge, attacker, now)
	if !errors.Is(err, stepup.ErrSubMismatch) {
		t.Fatalf("cross-account credential error = %v, want ErrSubMismatch", err)
	}
	if reason := stepup.ReasonOf(err); reason != stepup.ReasonSubMismatch {
		t.Fatalf("ReasonOf = %q, want %q", reason, stepup.ReasonSubMismatch)
	}

	anonymous := attacker
	anonymous.Subject = ""
	if err := stepup.VerifyStepUp(policy, challenge, anonymous, now); !errors.Is(err, stepup.ErrSubMismatch) {
		t.Fatalf("empty-sub credential error = %v, want ErrSubMismatch", err)
	}
}

// TestVerifyStepUpAuthTimeTampering covers negative and overflow auth_time
// manipulation at both the struct and JSON decoding boundaries.
func TestVerifyStepUpAuthTimeTampering(t *testing.T) {
	policy := paymentPolicy(t)
	challenge := stepUpChallenge(policy, sessionUser, fixedBase)
	now := fixedBase.Add(2 * time.Second)

	negative := stepup.Claims{Subject: sessionUser, ACR: acrLoa3, AuthTime: -1}
	if err := stepup.VerifyStepUp(policy, challenge, negative, now); !errors.Is(err, stepup.ErrAuthTimeInvalid) {
		t.Fatalf("negative auth_time error = %v, want ErrAuthTimeInvalid", err)
	}

	overflow := stepup.Claims{Subject: sessionUser, ACR: acrLoa3, AuthTime: math.MaxInt64}
	if err := stepup.VerifyStepUp(policy, challenge, overflow, now); !errors.Is(err, stepup.ErrAuthTimeInvalid) {
		t.Fatalf("MaxInt64 auth_time error = %v, want ErrAuthTimeInvalid", err)
	}

	_, err := stepup.ParseClaimsJSON([]byte(`{"sub":"user-42","acr":"` + acrLoa3 + `","auth_time":99999999999999999999999}`))
	if !errors.Is(err, stepup.ErrAuthTimeInvalid) {
		t.Fatalf("overflow JSON auth_time error = %v, want ErrAuthTimeInvalid", err)
	}

	_, err = stepup.ParseClaimsJSON([]byte(`{"sub":"user-42","auth_time":-99}`))
	if !errors.Is(err, stepup.ErrAuthTimeInvalid) {
		t.Fatalf("negative JSON auth_time error = %v, want ErrAuthTimeInvalid", err)
	}
}

func TestVerifyStepUpStaleFreshCredential(t *testing.T) {
	policy := paymentPolicy(t) // max_age 300s
	challenge := stepUpChallenge(policy, sessionUser, fixedBase)

	fresh := stepup.Claims{
		Subject:  sessionUser,
		ACR:      acrLoa3,
		AMR:      []string{"mfa"},
		AuthTime: fixedBase.Unix() + 1,
	}
	later := fixedBase.Add(400 * time.Second) // beyond max_age after issuance
	if err := stepup.VerifyStepUp(policy, challenge, fresh, later); !errors.Is(err, stepup.ErrAuthTimeStale) {
		t.Fatalf("aged credential error = %v, want ErrAuthTimeStale", err)
	}
}

func TestVerifyStepUpInvalidPolicy(t *testing.T) {
	challenge := stepUpChallenge(stepup.Policy{}, sessionUser, fixedBase)
	err := stepup.VerifyStepUp(stepup.Policy{}, challenge, stepup.Claims{Subject: sessionUser}, fixedBase)
	if !errors.Is(err, stepup.ErrInvalidPolicy) {
		t.Fatalf("invalid policy error = %v, want ErrInvalidPolicy", err)
	}
}
