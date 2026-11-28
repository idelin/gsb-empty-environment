package paseto

import (
	"errors"
	"strings"
	"testing"
	"time"
)

func sampleClaims(now time.Time) *Claims {
	return &Claims{
		RegisteredClaims: RegisteredClaims{
			Issuer:     "auth.platform",
			Subject:    "user-123",
			Audience:   &Audience{values: []string{"billing-api"}},
			Expiration: &NumericDate{now.Add(time.Hour)},
			NotBefore:  &NumericDate{now.Add(-time.Minute)},
			IssuedAt:   &NumericDate{now.Add(-time.Minute)},
			TokenID:    "jti-abc",
		},
		Extra: map[string]any{"tenant": "t-42"},
	}
}

func TestClaimsHappyPath(t *testing.T) {
	now := time.Now().UTC()
	claims := sampleClaims(now)
	data, err := claims.MarshalJSON()
	if err != nil {
		t.Fatal(err)
	}
	var parsed Claims
	if err := decodeJSONClaims(data, &parsed); err != nil {
		t.Fatal(err)
	}
	err = parsed.Validate(ExpectedClaims{
		Issuer:   "auth.platform",
		Audience: "billing-api",
		Subject:  "user-123",
		TokenID:  "jti-abc",
		Now:      now,
	})
	if err != nil {
		t.Fatalf("valid claims rejected: %v", err)
	}
	if parsed.Extra["tenant"] != "t-42" {
		t.Fatal("custom claim not preserved")
	}
}

func TestClaimsTimeBoundaries(t *testing.T) {
	now := time.Unix(1_700_000_000, 0).UTC()

	expired := sampleClaims(now)
	expired.Expiration = &NumericDate{now.Add(-time.Second)}
	if err := expired.Validate(ExpectedClaims{Now: now}); !errors.Is(err, ErrClaimValidation) {
		t.Fatalf("expired token accepted: %v", err)
	}

	// Leeway tolerates a small clock skew.
	if err := expired.Validate(ExpectedClaims{Now: now, Leeway: 5 * time.Second}); err != nil {
		t.Fatalf("leeway should accept just-expired token: %v", err)
	}

	future := sampleClaims(now)
	future.NotBefore = &NumericDate{now.Add(time.Hour)}
	if err := future.Validate(ExpectedClaims{Now: now}); !errors.Is(err, ErrClaimValidation) {
		t.Fatalf("future nbf token accepted: %v", err)
	}

	futureIat := sampleClaims(now)
	futureIat.IssuedAt = &NumericDate{now.Add(time.Hour)}
	if err := futureIat.Validate(ExpectedClaims{Now: now}); !errors.Is(err, ErrClaimValidation) {
		t.Fatalf("future iat token accepted: %v", err)
	}
}

func TestClaimsBindingMismatch(t *testing.T) {
	now := time.Now().UTC()
	claims := sampleClaims(now)

	if err := claims.Validate(ExpectedClaims{Issuer: "evil", Now: now}); !errors.Is(err, ErrClaimValidation) {
		t.Fatalf("issuer mismatch accepted: %v", err)
	}
	if err := claims.Validate(ExpectedClaims{Audience: "other-api", Now: now}); !errors.Is(err, ErrClaimValidation) {
		t.Fatalf("audience mismatch accepted: %v", err)
	}
	if err := claims.Validate(ExpectedClaims{Subject: "user-999", Now: now}); !errors.Is(err, ErrClaimValidation) {
		t.Fatalf("subject mismatch accepted: %v", err)
	}

	// Audience may be an array; membership must be honored.
	multi := sampleClaims(now)
	multi.Audience = &Audience{values: []string{"a", "b", "c"}}
	if err := multi.Validate(ExpectedClaims{Audience: "b", Now: now}); err != nil {
		t.Fatalf("array audience membership failed: %v", err)
	}
	if err := multi.Validate(ExpectedClaims{Audience: "z", Now: now}); !errors.Is(err, ErrClaimValidation) {
		t.Fatal("non-member audience accepted")
	}
}

func TestNumericDateStrictParsing(t *testing.T) {
	var n NumericDate
	if err := n.UnmarshalJSON([]byte(`"1700000000"`)); err == nil {
		t.Fatal("string NumericDate must be rejected")
	}
	if err := n.UnmarshalJSON([]byte(`true`)); err == nil {
		t.Fatal("boolean NumericDate must be rejected")
	}
	if err := n.UnmarshalJSON([]byte(`1700000000.5`)); err != nil {
		t.Fatalf("fractional NumericDate rejected: %v", err)
	}
}

func TestJSONDepthDoSProtection(t *testing.T) {
	deep := strings.Repeat(`{"a":`, MaxJSONDepth+1) + `1` + strings.Repeat(`}`, MaxJSONDepth+1)
	if err := checkJSONDepth([]byte(deep)); !errors.Is(err, ErrInvalidFooter) {
		t.Fatalf("deeply nested JSON accepted: %v", err)
	}
	within := strings.Repeat(`{"a":`, MaxJSONDepth-1) + `1` + strings.Repeat(`}`, MaxJSONDepth-1)
	if err := checkJSONDepth([]byte(within)); err != nil {
		t.Fatalf("within-limit JSON rejected: %v", err)
	}

	// decodeJSONObjectStrict rejects arrays, scalars and trailing tokens.
	if _, err := decodeJSONObjectStrict([]byte(`[1,2]`)); !errors.Is(err, ErrInvalidFooter) {
		t.Fatalf("array footer accepted: %v", err)
	}
	if _, err := decodeJSONObjectStrict([]byte(`{"a":1} trailing`)); !errors.Is(err, ErrInvalidFooter) {
		t.Fatalf("trailing token accepted: %v", err)
	}

	big := make([]byte, MaxFooterLength+1)
	if _, err := decodeJSONObjectStrict(big); !errors.Is(err, ErrInvalidFooter) {
		t.Fatalf("oversized footer accepted: %v", err)
	}
}

func TestEndToEndClaimsWithImplicitAssertion(t *testing.T) {
	now := time.Now().UTC()
	pub, priv := newTestKeyPair(t)
	claims := sampleClaims(now)
	implicit := []byte("tenant-42|tls-channel-binding")

	token, err := SignClaims(priv, claims, &Options{ImplicitAssertion: implicit})
	if err != nil {
		t.Fatal(err)
	}

	parsed, err := VerifyClaims(pub, token, ExpectedClaims{Issuer: "auth.platform", Audience: "billing-api", Now: now}, &Options{ImplicitAssertion: implicit})
	if err != nil {
		t.Fatalf("end-to-end verify failed: %v", err)
	}
	if parsed.Subject != "user-123" {
		t.Fatal("subject lost in round trip")
	}

	// Replaying the token in another implicit context is rejected.
	if _, err := VerifyClaims(pub, token, ExpectedClaims{Issuer: "auth.platform", Audience: "billing-api", Now: now}, &Options{ImplicitAssertion: []byte("tenant-99")}); !errors.Is(err, ErrInvalidSignature) {
		t.Fatalf("cross-context replay accepted: %v", err)
	}
}

func TestEndToEndLocalClaims(t *testing.T) {
	now := time.Now().UTC()
	key := testLocalKey(t)
	claims := sampleClaims(now)
	token, err := EncryptClaims(key, claims, nil)
	if err != nil {
		t.Fatal(err)
	}
	parsed, err := DecryptClaims(key, token, ExpectedClaims{Issuer: "auth.platform", Now: now}, nil)
	if err != nil {
		t.Fatalf("local claims round trip failed: %v", err)
	}
	if parsed.Issuer != "auth.platform" {
		t.Fatal("issuer lost in local round trip")
	}
}
