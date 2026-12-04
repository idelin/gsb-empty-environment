package sts_test

import (
	"context"
	"crypto/ecdsa"
	"crypto/elliptic"
	"crypto/rand"
	"crypto/rsa"
	"encoding/base64"
	"encoding/json"
	"fmt"
	"net/url"
	"strings"
	"testing"
	"time"

	"formal.local/w05-9ecee17348/sts"
)

const (
	issuerA    = "https://idp.tenant-a.example"
	issuerB    = "https://idp.tenant-b.example"
	stsIssuer  = "https://sts.example"
	tenantA    = "tenant-a"
	tenantB    = "tenant-b"
	audAPI     = "api://orders"
	audBilling = "api://billing"
)

type fixture struct {
	service  *sts.Service
	resolver *sts.StaticKeyResolver
	policy   *sts.MemoryPolicy
	now      time.Time
	signers  map[string]sts.Signer
}

func newFixture(t *testing.T, maxDepth int) *fixture {
	t.Helper()

	rsaKey, err := rsa.GenerateKey(rand.Reader, 2048)
	if err != nil {
		t.Fatalf("rsa key: %v", err)
	}
	ecKey, err := ecdsa.GenerateKey(elliptic.P256(), rand.Reader)
	if err != nil {
		t.Fatalf("ec key: %v", err)
	}
	hmacSecret := make([]byte, 32)
	if _, err := rand.Read(hmacSecret); err != nil {
		t.Fatalf("hmac secret: %v", err)
	}
	otherSecret := make([]byte, 32)
	if _, err := rand.Read(otherSecret); err != nil {
		t.Fatalf("hmac secret: %v", err)
	}

	signers := map[string]sts.Signer{
		"rsa":  sts.RSASigner{PrivateKey: rsaKey, Alg: "RS256", Kid: "rsa-1"},
		"ec":   sts.ECDSASigner{PrivateKey: ecKey, Alg: "ES256", Kid: "ec-1"},
		"hmac": sts.HMACSigner{Secret: hmacSecret, Alg: "HS256", Kid: "hmac-1"},
	}

	resolver := sts.NewStaticKeyResolver()
	resolver.RegisterKey("rsa-1", &rsaKey.PublicKey)
	resolver.RegisterKey("ec-1", &ecKey.PublicKey)
	resolver.RegisterKey("hmac-1", hmacSecret)
	resolver.RegisterKey("other-hmac", otherSecret)
	resolver.RegisterIssuerKey(stsIssuer, &ecKey.PublicKey)

	policy := sts.NewMemoryPolicy()
	now := time.Date(2026, 12, 5, 8, 0, 0, 0, time.UTC)
	config := sts.Config{
		Issuer:             stsIssuer,
		Signer:             signers["ec"],
		KeyResolver:        resolver,
		Policy:             policy,
		MaxDelegationDepth: maxDepth,
		ExpectedAudience:   []string{audAPI},
		ClockSkew:          time.Minute,
		Now:                func() time.Time { return now },
	}
	service, err := sts.NewService(config)
	if err != nil {
		t.Fatalf("new service: %v", err)
	}
	return &fixture{
		service:  service,
		resolver: resolver,
		policy:   policy,
		now:      now,
		signers:  signers,
	}
}

func token(t *testing.T, signer sts.Signer, claims sts.Claims) string {
	t.Helper()
	raw, err := sts.Issue(signer, claims)
	if err != nil {
		t.Fatalf("issue token: %v", err)
	}
	return raw
}

func baseClaims(sub string, expiry time.Time) sts.Claims {
	return sts.Claims{
		Issuer:    issuerA,
		Subject:   sub,
		Audience:  sts.Audience{audAPI},
		Expiry:    sts.NumericDate{Time: expiry, Valid: true},
		NotBefore: sts.NumericDate{Time: time.Now().Add(-time.Hour), Valid: true},
		IssuedAt:  sts.NumericDate{Time: time.Now(), Valid: true},
		Scope:     "read write admin",
		Tenant:    tenantA,
	}
}

func exchangeParams(subject, subjectType string, extra url.Values) url.Values {
	values := url.Values{}
	values.Set("grant_type", sts.GrantTypeTokenExchange)
	values.Set("subject_token", subject)
	values.Set("subject_token_type", subjectType)
	for key, entries := range extra {
		for _, entry := range entries {
			values.Add(key, entry)
		}
	}
	return values
}

func parseIssued(t *testing.T, f *fixture, raw string) sts.Claims {
	t.Helper()
	verified, err := sts.Verify(context.Background(), raw, f.resolver, sts.VerifyOptions{
		ExpectedAudience: []string{audAPI},
		Now:              func() time.Time { return f.now },
	})
	if err != nil {
		t.Fatalf("verify issued token: %v", err)
	}
	return verified.Claims
}

func expectErrorCode(t *testing.T, err error, code string) {
	t.Helper()
	if err == nil {
		t.Fatalf("expected error %s, got success", code)
	}
	if got := sts.ErrorCode(err); got != code {
		t.Fatalf("expected error code %s, got %s (%v)", code, got, err)
	}
}

func decodeRawParts(t *testing.T, raw string) (sts.Header, sts.Claims) {
	t.Helper()
	parts := strings.Split(raw, ".")
	if len(parts) != 3 {
		t.Fatalf("token has %d parts", len(parts))
	}
	headerBytes, err := base64.RawURLEncoding.DecodeString(parts[0])
	if err != nil {
		t.Fatalf("decode header: %v", err)
	}
	payloadBytes, err := base64.RawURLEncoding.DecodeString(parts[1])
	if err != nil {
		t.Fatalf("decode payload: %v", err)
	}
	var header sts.Header
	var claims sts.Claims
	if err := json.Unmarshal(headerBytes, &header); err != nil {
		t.Fatalf("unmarshal header: %v", err)
	}
	if err := json.Unmarshal(payloadBytes, &claims); err != nil {
		t.Fatalf("unmarshal claims: %v", err)
	}
	return header, claims
}

func mustParseRequest(raw string) sts.ExchangeRequest {
	values, err := url.ParseQuery(raw)
	if err != nil {
		panic(fmt.Sprintf("parse query: %v", err))
	}
	return sts.ParseRequest(values)
}

func encodeSegment(value string) string {
	return base64.RawURLEncoding.EncodeToString([]byte(value))
}

func mustSecret(size int) []byte {
	secret := make([]byte, size)
	if _, err := rand.Read(secret); err != nil {
		panic(err)
	}
	return secret
}
