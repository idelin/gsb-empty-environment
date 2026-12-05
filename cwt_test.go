package aceoscore

import (
	"bytes"
	"errors"
	"testing"
	"time"
)

func TestParseFullCWTClaims(t *testing.T) {
	spec := defaultCWTSpec()
	token := buildCWT(t, spec)
	claims, err := ParseClaims(token)
	if err != nil {
		t.Fatalf("ParseClaims: %v", err)
	}
	if claims.Issuer != "https://as.example.com" {
		t.Fatalf("iss = %q", claims.Issuer)
	}
	if claims.Subject != "client-0001" {
		t.Fatalf("sub = %q", claims.Subject)
	}
	if len(claims.Audience) != 1 || claims.Audience[0] != "rs-edge.example" {
		t.Fatalf("aud = %v", claims.Audience)
	}
	if claims.ExpiresAt == nil || claims.NotBefore == nil || claims.IssuedAt == nil {
		t.Fatal("time claims missing")
	}
	if !claims.ExpiresAt.After(testNow) || claims.NotBefore.After(testNow) {
		t.Fatalf("time bounds wrong: exp=%v nbf=%v", claims.ExpiresAt, claims.NotBefore)
	}
	if !bytes.Equal(claims.CTI, spec.CTI) {
		t.Fatalf("cti = %x", claims.CTI)
	}
	if claims.Scope != "temperature_h firmware_p" || len(claims.Scopes) != 2 {
		t.Fatalf("scope = %q tokens=%v", claims.Scope, claims.Scopes)
	}
	if claims.Material == nil || claims.Material.AEADAlg != 10 {
		t.Fatal("cnf.osc material not parsed")
	}
}

func TestParseCWTAudienceArrayAndScopeArray(t *testing.T) {
	spec := defaultCWTSpec()
	spec.Audience = []any{"other-rs", "rs-edge.example", "third"}
	spec.Scope = []any{"read", "write"}
	claims, err := ParseClaims(buildCWT(t, spec))
	if err != nil {
		t.Fatal(err)
	}
	if !claims.HasAudience("rs-edge.example") || !claims.HasScope("write") {
		t.Fatalf("array aud/scope not handled: aud=%v scope=%v", claims.Audience, claims.Scopes)
	}
}

func TestValidateAcceptsValidToken(t *testing.T) {
	claims, err := ParseClaims(buildCWT(t, defaultCWTSpec()))
	if err != nil {
		t.Fatal(err)
	}
	store := NewMemoryCTIStore()
	store.SetClock(testClock())
	policy := ValidationPolicy{
		Audience: "rs-edge.example",
		Issuer:   "https://as.example.com",
		Now:      testClock(),
		CTIStore: store,
	}
	if err := claims.Validate(policy); err != nil {
		t.Fatalf("Validate: %v", err)
	}
}

func TestValidateCrossAudienceBlocked(t *testing.T) {
	spec := defaultCWTSpec()
	spec.Audience = "some-other-rs.example"
	claims, err := ParseClaims(buildCWT(t, spec))
	if err != nil {
		t.Fatal(err)
	}
	err = claims.Validate(ValidationPolicy{Audience: "rs-edge.example", Now: testClock()})
	requireErrorCode(t, err, ErrAudienceMismatch)
}

func TestValidateAudienceArrayWithoutTarget(t *testing.T) {
	spec := defaultCWTSpec()
	spec.Audience = []any{"a", "b"}
	claims, _ := ParseClaims(buildCWT(t, spec))
	err := claims.Validate(ValidationPolicy{Audience: "rs-edge.example", Now: testClock()})
	requireErrorCode(t, err, ErrAudienceMismatch)
}

func TestValidateIssuerMismatch(t *testing.T) {
	claims, _ := ParseClaims(buildCWT(t, defaultCWTSpec()))
	err := claims.Validate(ValidationPolicy{
		Audience: "rs-edge.example",
		Issuer:   "https://evil-as.example",
		Now:      testClock(),
	})
	requireErrorCode(t, err, ErrIssuerMismatch)
}

func TestValidateExpiredTokenRejected(t *testing.T) {
	spec := defaultCWTSpec()
	spec.ExpOffset = -time.Minute // expired one minute before the clock
	claims, _ := ParseClaims(buildCWT(t, spec))
	err := claims.Validate(ValidationPolicy{Audience: "rs-edge.example", Now: testClock()})
	requireErrorCode(t, err, ErrTokenExpired)

	// Leeway absorbs small skew.
	err = claims.Validate(ValidationPolicy{
		Audience: "rs-edge.example",
		Now:      testClock(),
		Leeway:   2 * time.Minute,
	})
	if err != nil {
		t.Fatalf("token within leeway should pass, got %v", err)
	}
}

func TestValidateNotBeforeFutureRejected(t *testing.T) {
	spec := defaultCWTSpec()
	spec.NbfOffset = time.Hour // nbf one hour in the future
	claims, _ := ParseClaims(buildCWT(t, spec))
	err := claims.Validate(ValidationPolicy{Audience: "rs-edge.example", Now: testClock()})
	requireErrorCode(t, err, ErrTokenNotYetValid)

	// nbf in the past is accepted.
	spec2 := defaultCWTSpec()
	spec2.NbfOffset = -time.Hour
	claims2, _ := ParseClaims(buildCWT(t, spec2))
	if err := claims2.Validate(ValidationPolicy{Audience: "rs-edge.example", Now: testClock()}); err != nil {
		t.Fatalf("past nbf should pass: %v", err)
	}
}

func TestValidateMissingExpAndCTI(t *testing.T) {
	spec := defaultCWTSpec()
	spec.IncludeExp = false
	claims, _ := ParseClaims(buildCWT(t, spec))
	err := claims.Validate(ValidationPolicy{Audience: "rs-edge.example", Now: testClock()})
	requireErrorCode(t, err, ErrMissingClaim)

	spec2 := defaultCWTSpec()
	spec2.CTI = nil
	claims2, _ := ParseClaims(buildCWT(t, spec2))
	err = claims2.Validate(ValidationPolicy{Audience: "rs-edge.example", Now: testClock()})
	requireErrorCode(t, err, ErrMissingClaim)
}

func TestCTIStoreRejectsReplay(t *testing.T) {
	store := NewMemoryCTIStore()
	store.SetClock(testClock())
	cti := []byte("cti-abc")
	exp := testNow.Add(time.Hour)
	if err := store.Consume(cti, exp); err != nil {
		t.Fatalf("first consume: %v", err)
	}
	err := store.Consume(cti, exp)
	requireErrorCode(t, err, ErrCTIReplay)

	// Expired entries are purged and can be reused.
	store.SetClock(clockAt(testNow.Add(2 * time.Hour)))
	if err := store.Consume(cti, exp); err != nil {
		t.Fatalf("expired cti should be purged: %v", err)
	}

	// Explicit revocation sticks.
	store.Revoke([]byte("revoked-cti"))
	requireErrorCode(t, store.Consume([]byte("revoked-cti"), testNow.Add(time.Hour)), ErrCTIReplay)
}

func TestValidateCTIReplayThroughPolicy(t *testing.T) {
	store := NewMemoryCTIStore()
	store.SetClock(testClock())
	policy := ValidationPolicy{Audience: "rs-edge.example", Now: testClock(), CTIStore: store}
	claims, _ := ParseClaims(buildCWT(t, defaultCWTSpec()))
	if err := claims.Validate(policy); err != nil {
		t.Fatalf("first validate: %v", err)
	}
	claims2, _ := ParseClaims(buildCWT(t, defaultCWTSpec()))
	err := claims2.Validate(policy)
	requireErrorCode(t, err, ErrCTIReplay)
}

func TestParseClaimsRejectsNonMap(t *testing.T) {
	if _, err := ParseClaims(mustEncode(t, []any{1, 2, 3})); !errors.Is(err, ErrMalformedToken) {
		t.Fatalf("non-map CWT: %v", err)
	}
	if _, err := ParseClaims([]byte{0xff}); !errors.Is(err, ErrMalformedToken) {
		t.Fatalf("garbage CWT: %v", err)
	}
}

func TestGatewayConfigRequiresAudience(t *testing.T) {
	_, err := NewGateway(GatewayConfig{})
	requireErrorCode(t, err, ErrConfiguration)
}
