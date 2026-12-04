package sts_test

import (
	"context"
	"net/url"
	"testing"
	"time"

	"formal.local/w05-9ecee17348/sts"
)

func TestImpersonationRequiresExplicitGrant(t *testing.T) {
	f := newFixture(t, 4)
	subject := token(t, f.signers["rsa"], baseClaims("user-1", f.now.Add(time.Hour)))
	caller := &sts.Caller{Subject: "svc-reporting", Tenant: tenantA}

	values := exchangeParams(subject, sts.TokenTypeAccessToken, url.Values{
		"requested_subject": {"user-1"},
		"scope":             {"read"},
	})
	_, err := f.service.Exchange(context.Background(), sts.ParseRequest(values), caller)
	expectErrorCode(t, err, sts.ErrAccessDenied)

	// Grant for a different subject does not authorize user-1.
	f.policy.Grant("svc-reporting", sts.Grant{
		Tenant:           tenantA,
		Subject:          "user-2",
		AllowImpersonate: true,
	})
	_, err = f.service.Exchange(context.Background(), sts.ParseRequest(values), caller)
	expectErrorCode(t, err, sts.ErrAccessDenied)

	// A second caller holding an exact subject grant succeeds in impersonation.
	otherCaller := &sts.Caller{Subject: "svc-audit", Tenant: tenantA}
	f.policy.Grant("svc-audit", sts.Grant{
		Tenant:            tenantA,
		Subject:           "user-1",
		AllowImpersonate:  true,
		ImpersonateScopes: []string{"read"},
	})
	response, err := f.service.Exchange(context.Background(), sts.ParseRequest(values), otherCaller)
	if err != nil {
		t.Fatalf("authorized impersonation: %v", err)
	}
	if response.Mode != sts.ModeImpersonation {
		t.Fatalf("mode = %s, want impersonation", response.Mode)
	}
	claims := parseIssued(t, f, response.RawToken)
	if claims.Subject != "user-1" || claims.Actor != nil {
		t.Fatalf("impersonation token must keep target sub without act chain: %+v", claims)
	}
	if claims.Scope != "read" {
		t.Fatalf("scope = %q", claims.Scope)
	}
}

func TestImpersonationScopeGrantIsolation(t *testing.T) {
	f := newFixture(t, 4)
	subject := token(t, f.signers["rsa"], baseClaims("user-1", f.now.Add(time.Hour)))
	caller := &sts.Caller{Subject: "svc-reporting", Tenant: tenantA}
	f.policy.Grant("svc-reporting", sts.Grant{
		Tenant:            tenantA,
		Subject:           "user-1",
		AllowImpersonate:  true,
		ImpersonateScopes: []string{"read"},
	})

	values := exchangeParams(subject, sts.TokenTypeAccessToken, url.Values{
		"scope": {"write"},
	})
	_, err := f.service.Exchange(context.Background(), sts.ParseRequest(values), caller)
	expectErrorCode(t, err, sts.ErrAccessDenied)
}

func TestPolicyTenantIsolation(t *testing.T) {
	f := newFixture(t, 4)
	subject := token(t, f.signers["rsa"], baseClaims("user-1", f.now.Add(time.Hour)))

	// Grant exists but only in tenant B; it must never match a tenant A token.
	caller := &sts.Caller{Subject: "svc-foreign", Tenant: tenantA}
	f.policy.Grant("svc-foreign", sts.Grant{
		Tenant:           tenantB,
		Subject:          "user-1",
		AllowImpersonate: true,
	})

	values := exchangeParams(subject, sts.TokenTypeAccessToken, nil)
	_, err := f.service.Exchange(context.Background(), sts.ParseRequest(values), caller)
	expectErrorCode(t, err, sts.ErrAccessDenied)
}

func TestImpersonationRequestedSubjectMismatch(t *testing.T) {
	f := newFixture(t, 4)
	subject := token(t, f.signers["rsa"], baseClaims("user-1", f.now.Add(time.Hour)))
	caller := &sts.Caller{Subject: "svc-reporting", Tenant: tenantA}
	f.policy.Grant("svc-reporting", sts.Grant{
		Tenant:           tenantA,
		Subject:          "user-2",
		AllowImpersonate: true,
	})

	values := exchangeParams(subject, sts.TokenTypeAccessToken, url.Values{
		"requested_subject": {"user-2"},
	})
	_, err := f.service.Exchange(context.Background(), sts.ParseRequest(values), caller)
	expectErrorCode(t, err, sts.ErrAccessDenied)
}
