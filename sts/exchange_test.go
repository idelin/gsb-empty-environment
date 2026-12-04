package sts_test

import (
	"context"
	"net/url"
	"testing"
	"time"

	"formal.local/w05-9ecee17348/sts"
)

func TestRequestValidation(t *testing.T) {
	f := newFixture(t, 4)

	tests := []struct {
		name   string
		values url.Values
		code   string
	}{
		{
			name: "wrong grant type",
			values: url.Values{
				"grant_type": {"authorization_code"},
			},
			code: sts.ErrUnsupportedGrantType,
		},
		{
			name: "missing subject token",
			values: url.Values{
				"grant_type":         {sts.GrantTypeTokenExchange},
				"subject_token_type": {sts.TokenTypeAccessToken},
			},
			code: sts.ErrInvalidRequest,
		},
		{
			name: "missing subject token type",
			values: url.Values{
				"grant_type":    {sts.GrantTypeTokenExchange},
				"subject_token": {"abc"},
			},
			code: sts.ErrInvalidRequest,
		},
		{
			name: "refresh token rejected",
			values: url.Values{
				"grant_type":         {sts.GrantTypeTokenExchange},
				"subject_token":      {"abc"},
				"subject_token_type": {sts.TokenTypeRefresh},
			},
			code: sts.ErrUnsupportedTokenType,
		},
		{
			name: "actor token without type",
			values: url.Values{
				"grant_type":         {sts.GrantTypeTokenExchange},
				"subject_token":      {"abc"},
				"subject_token_type": {sts.TokenTypeAccessToken},
				"actor_token":        {"def"},
			},
			code: sts.ErrInvalidRequest,
		},
	}
	for _, tt := range tests {
		t.Run(tt.name, func(t *testing.T) {
			request := sts.ParseRequest(tt.values)
			_, err := f.service.Exchange(context.Background(), request, nil)
			expectErrorCode(t, err, tt.code)
		})
	}
}

func TestSelfExchangeAttenuatesScopesAndAudience(t *testing.T) {
	f := newFixture(t, 4)
	expiry := f.now.Add(time.Hour)
	subject := token(t, f.signers["rsa"], baseClaims("user-1", expiry))

	values := exchangeParams(subject, sts.TokenTypeAccessToken, url.Values{
		"scope":    {"read"},
		"audience": {audAPI},
	})
	response, err := f.service.Exchange(context.Background(), sts.ParseRequest(values), nil)
	if err != nil {
		t.Fatalf("exchange: %v", err)
	}
	if response.Mode != sts.ModeSelf {
		t.Fatalf("mode = %s, want self", response.Mode)
	}
	claims := parseIssued(t, f, response.RawToken)
	if claims.Subject != "user-1" {
		t.Fatalf("sub = %s", claims.Subject)
	}
	if claims.Scope != "read" {
		t.Fatalf("scope = %q, want read", claims.Scope)
	}
	if len(claims.Audience) != 1 || claims.Audience[0] != audAPI {
		t.Fatalf("aud = %v", []string(claims.Audience))
	}
	if !claims.Expiry.Time.Equal(expiry) {
		t.Fatalf("exp = %v, want %v", claims.Expiry.Time, expiry)
	}
	if claims.Issuer != stsIssuer || claims.Actor != nil {
		t.Fatalf("unexpected claims: %+v", claims)
	}
}

func TestScopeEscalationBlocked(t *testing.T) {
	f := newFixture(t, 4)
	subject := token(t, f.signers["rsa"], baseClaims("user-1", f.now.Add(time.Hour)))

	values := exchangeParams(subject, sts.TokenTypeAccessToken, url.Values{
		"scope": {"read superuser"},
	})
	_, err := f.service.Exchange(context.Background(), sts.ParseRequest(values), nil)
	expectErrorCode(t, err, sts.ErrInvalidScope)
}

func TestAudienceEscalationBlocked(t *testing.T) {
	f := newFixture(t, 4)
	subject := token(t, f.signers["rsa"], baseClaims("user-1", f.now.Add(time.Hour)))

	values := exchangeParams(subject, sts.TokenTypeAccessToken, url.Values{
		"audience": {audBilling},
	})
	_, err := f.service.Exchange(context.Background(), sts.ParseRequest(values), nil)
	expectErrorCode(t, err, sts.ErrAccessDenied)

	values = exchangeParams(subject, sts.TokenTypeAccessToken, url.Values{
		"resource": {audBilling},
	})
	_, err = f.service.Exchange(context.Background(), sts.ParseRequest(values), nil)
	expectErrorCode(t, err, sts.ErrAccessDenied)
}

func TestLifetimeExtensionBlocked(t *testing.T) {
	f := newFixture(t, 4)
	subject := token(t, f.signers["ec"], baseClaims("user-1", f.now.Add(time.Hour)))

	values := exchangeParams(subject, sts.TokenTypeAccessToken, url.Values{
		"requested_expiry": {f.now.Add(2 * time.Hour).Format(time.RFC3339)},
	})
	_, err := f.service.Exchange(context.Background(), sts.ParseRequest(values), nil)
	expectErrorCode(t, err, sts.ErrAccessDenied)

	values = exchangeParams(subject, sts.TokenTypeAccessToken, url.Values{
		"requested_expiry": {f.now.Add(30 * time.Minute).Format(time.RFC3339)},
	})
	response, err := f.service.Exchange(context.Background(), sts.ParseRequest(values), nil)
	if err != nil {
		t.Fatalf("shortened expiry exchange: %v", err)
	}
	claims := parseIssued(t, f, response.RawToken)
	if !claims.Expiry.Time.Equal(f.now.Add(30 * time.Minute)) {
		t.Fatalf("exp = %v", claims.Expiry.Time)
	}
}

func TestTokenTypeSwitchBlocked(t *testing.T) {
	f := newFixture(t, 4)
	subject := token(t, f.signers["rsa"], baseClaims("user-1", f.now.Add(time.Hour)))

	values := exchangeParams(subject, sts.TokenTypeAccessToken, url.Values{
		"requested_token_type": {sts.TokenTypeIDToken},
	})
	_, err := f.service.Exchange(context.Background(), sts.ParseRequest(values), nil)
	expectErrorCode(t, err, sts.ErrUnsupportedTokenType)

	values = exchangeParams(subject, sts.TokenTypeAccessToken, url.Values{
		"requested_token_type": {sts.TokenTypeAccessToken},
	})
	response, err := f.service.Exchange(context.Background(), sts.ParseRequest(values), nil)
	if err != nil {
		t.Fatalf("same-type exchange failed: %v", err)
	}
	if response.IssuedTokenType != sts.TokenTypeAccessToken {
		t.Fatalf("issued type = %s", response.IssuedTokenType)
	}
}

func TestExpiredAndNotBeforeAndAudienceClaims(t *testing.T) {
	f := newFixture(t, 4)

	expired := baseClaims("user-1", f.now.Add(-time.Minute))
	_, err := f.service.Exchange(context.Background(), sts.ParseRequest(exchangeParams(
		token(t, f.signers["rsa"], expired), sts.TokenTypeAccessToken, nil)), nil)
	expectErrorCode(t, err, sts.ErrInvalidToken)

	futureClaims := baseClaims("user-1", f.now.Add(time.Hour))
	futureClaims.NotBefore = sts.NumericDate{Time: f.now.Add(time.Hour), Valid: true}
	_, err = f.service.Exchange(context.Background(), sts.ParseRequest(exchangeParams(
		token(t, f.signers["rsa"], futureClaims), sts.TokenTypeAccessToken, nil)), nil)
	expectErrorCode(t, err, sts.ErrInvalidToken)

	wrongAud := baseClaims("user-1", f.now.Add(time.Hour))
	wrongAud.Audience = sts.Audience{audBilling}
	_, err = f.service.Exchange(context.Background(), sts.ParseRequest(exchangeParams(
		token(t, f.signers["rsa"], wrongAud), sts.TokenTypeAccessToken, nil)), nil)
	expectErrorCode(t, err, sts.ErrInvalidToken)
}

func TestCrossTenantSubjectConfusionBlocked(t *testing.T) {
	f := newFixture(t, 4)
	subjectClaims := baseClaims("user-1", f.now.Add(time.Hour))
	subjectClaims.Issuer = issuerB
	subjectClaims.Tenant = tenantB
	subject := token(t, f.signers["rsa"], subjectClaims)

	caller := &sts.Caller{Subject: "svc-gateway", Tenant: tenantA}
	values := exchangeParams(subject, sts.TokenTypeAccessToken, nil)
	_, err := f.service.Exchange(context.Background(), sts.ParseRequest(values), caller)
	expectErrorCode(t, err, sts.ErrAccessDenied)
}
