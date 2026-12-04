package sts_test

import (
	"context"
	"net/url"
	"testing"
	"time"

	"formal.local/w05-9ecee17348/sts"
)

func actorClaims(sub string, expiry time.Time) sts.Claims {
	claims := baseClaims(sub, expiry)
	claims.Scope = "read"
	return claims
}

func delegationParams(subject, actor string) url.Values {
	return exchangeParams(subject, sts.TokenTypeAccessToken, url.Values{
		"actor_token":      {actor},
		"actor_token_type": {sts.TokenTypeAccessToken},
		"scope":            {"read"},
	})
}

func TestMultiHopDelegationChain(t *testing.T) {
	f := newFixture(t, 4)
	gateway := &sts.Caller{Subject: "svc-gateway", Tenant: tenantA}
	f.policy.Grant("svc-gateway", sts.Grant{
		Tenant:        tenantA,
		Subject:       "*",
		AllowDelegate: true,
	})

	subject := token(t, f.signers["rsa"], baseClaims("user-1", f.now.Add(time.Hour)))
	actorA := token(t, f.signers["ec"], actorClaims("svc-a", f.now.Add(time.Hour)))

	response, err := f.service.Exchange(context.Background(),
		sts.ParseRequest(delegationParams(subject, actorA)), gateway)
	if err != nil {
		t.Fatalf("first hop: %v", err)
	}
	if response.Mode != sts.ModeDelegation {
		t.Fatalf("mode = %s", response.Mode)
	}
	claims := parseIssued(t, f, response.RawToken)
	if claims.Subject != "user-1" || claims.Actor == nil || claims.Actor.Sub != "svc-a" {
		t.Fatalf("unexpected first hop claims: %+v", claims)
	}

	actorB := token(t, f.signers["ec"], actorClaims("svc-b", f.now.Add(time.Hour)))
	second, err := f.service.Exchange(context.Background(),
		sts.ParseRequest(delegationParams(response.RawToken, actorB)), gateway)
	if err != nil {
		t.Fatalf("second hop: %v", err)
	}
	claims = parseIssued(t, f, second.RawToken)
	if claims.Subject != "user-1" {
		t.Fatalf("outer sub changed: %s", claims.Subject)
	}
	if claims.Actor == nil || claims.Actor.Sub != "svc-b" ||
		claims.Actor.Actor == nil || claims.Actor.Actor.Sub != "svc-a" {
		t.Fatalf("act chain not nested correctly: %+v", claims.Actor)
	}

	actorC := token(t, f.signers["ec"], actorClaims("svc-c", f.now.Add(time.Hour)))
	third, err := f.service.Exchange(context.Background(),
		sts.ParseRequest(delegationParams(second.RawToken, actorC)), gateway)
	if err != nil {
		t.Fatalf("third hop: %v", err)
	}
	claims = parseIssued(t, f, third.RawToken)
	if claims.Actor.Sub != "svc-c" ||
		claims.Actor.Actor.Sub != "svc-b" ||
		claims.Actor.Actor.Actor.Sub != "svc-a" {
		t.Fatalf("three-hop chain wrong: %+v", claims.Actor)
	}
}

func TestDelegationDepthLimit(t *testing.T) {
	f := newFixture(t, 2)
	gateway := &sts.Caller{Subject: "svc-gateway", Tenant: tenantA}
	f.policy.Grant("svc-gateway", sts.Grant{
		Tenant:        tenantA,
		Subject:       "*",
		AllowDelegate: true,
	})

	subject := token(t, f.signers["rsa"], baseClaims("user-1", f.now.Add(time.Hour)))
	actorA := token(t, f.signers["ec"], actorClaims("svc-a", f.now.Add(time.Hour)))
	first, err := f.service.Exchange(context.Background(),
		sts.ParseRequest(delegationParams(subject, actorA)), gateway)
	if err != nil {
		t.Fatalf("first hop: %v", err)
	}

	actorB := token(t, f.signers["ec"], actorClaims("svc-b", f.now.Add(time.Hour)))
	second, err := f.service.Exchange(context.Background(),
		sts.ParseRequest(delegationParams(first.RawToken, actorB)), gateway)
	if err != nil {
		t.Fatalf("second hop at depth limit: %v", err)
	}

	actorC := token(t, f.signers["ec"], actorClaims("svc-c", f.now.Add(time.Hour)))
	_, err = f.service.Exchange(context.Background(),
		sts.ParseRequest(delegationParams(second.RawToken, actorC)), gateway)
	expectErrorCode(t, err, sts.ErrAccessDenied)
}

func TestDelegationCycleDetected(t *testing.T) {
	f := newFixture(t, 8)
	gateway := &sts.Caller{Subject: "svc-gateway", Tenant: tenantA}
	f.policy.Grant("svc-gateway", sts.Grant{
		Tenant:        tenantA,
		Subject:       "*",
		AllowDelegate: true,
	})

	subject := token(t, f.signers["rsa"], baseClaims("user-1", f.now.Add(time.Hour)))
	actorA := token(t, f.signers["ec"], actorClaims("svc-a", f.now.Add(time.Hour)))
	first, err := f.service.Exchange(context.Background(),
		sts.ParseRequest(delegationParams(subject, actorA)), gateway)
	if err != nil {
		t.Fatalf("first hop: %v", err)
	}

	actorB := token(t, f.signers["ec"], actorClaims("svc-b", f.now.Add(time.Hour)))
	second, err := f.service.Exchange(context.Background(),
		sts.ParseRequest(delegationParams(first.RawToken, actorB)), gateway)
	if err != nil {
		t.Fatalf("second hop: %v", err)
	}

	// Replaying svc-a creates a cycle because svc-a is already in the chain.
	_, err = f.service.Exchange(context.Background(),
		sts.ParseRequest(delegationParams(second.RawToken, actorA)), gateway)
	expectErrorCode(t, err, sts.ErrAccessDenied)
}

func TestDelegationRequiresGrantAndMatchingTenant(t *testing.T) {
	f := newFixture(t, 4)
	subject := token(t, f.signers["rsa"], baseClaims("user-1", f.now.Add(time.Hour)))
	actorA := token(t, f.signers["ec"], actorClaims("svc-a", f.now.Add(time.Hour)))

	// No grant at all.
	gateway := &sts.Caller{Subject: "svc-gateway", Tenant: tenantA}
	_, err := f.service.Exchange(context.Background(),
		sts.ParseRequest(delegationParams(subject, actorA)), gateway)
	expectErrorCode(t, err, sts.ErrAccessDenied)

	// Grant exists but is scoped to a different tenant.
	f.policy.Grant("svc-gateway", sts.Grant{
		Tenant:        tenantB,
		Subject:       "*",
		AllowDelegate: true,
	})
	_, err = f.service.Exchange(context.Background(),
		sts.ParseRequest(delegationParams(subject, actorA)), gateway)
	expectErrorCode(t, err, sts.ErrAccessDenied)

	// Impersonation-only grant cannot be used for delegation.
	f.policy.Grant("svc-gateway", sts.Grant{
		Tenant:           tenantA,
		Subject:          "*",
		AllowImpersonate: true,
	})
	_, err = f.service.Exchange(context.Background(),
		sts.ParseRequest(delegationParams(subject, actorA)), gateway)
	expectErrorCode(t, err, sts.ErrAccessDenied)
}

func TestDelegationCrossTenantActorBlocked(t *testing.T) {
	f := newFixture(t, 4)
	gateway := &sts.Caller{Subject: "svc-gateway", Tenant: tenantA}
	f.policy.Grant("svc-gateway", sts.Grant{
		Tenant:        tenantA,
		Subject:       "*",
		AllowDelegate: true,
	})

	subject := token(t, f.signers["rsa"], baseClaims("user-1", f.now.Add(time.Hour)))
	otherTenantActor := actorClaims("svc-x", f.now.Add(time.Hour))
	otherTenantActor.Tenant = tenantB
	otherTenantActor.Issuer = issuerB
	actor := token(t, f.signers["ec"], otherTenantActor)

	_, err := f.service.Exchange(context.Background(),
		sts.ParseRequest(delegationParams(subject, actor)), gateway)
	expectErrorCode(t, err, sts.ErrAccessDenied)
}

func TestDelegationWithoutCallerBlocked(t *testing.T) {
	f := newFixture(t, 4)
	subject := token(t, f.signers["rsa"], baseClaims("user-1", f.now.Add(time.Hour)))
	actor := token(t, f.signers["ec"], actorClaims("svc-a", f.now.Add(time.Hour)))

	_, err := f.service.Exchange(context.Background(),
		sts.ParseRequest(delegationParams(subject, actor)), nil)
	expectErrorCode(t, err, sts.ErrAccessDenied)
}

func TestDelegationCycleInSubjectTokenRejected(t *testing.T) {
	f := newFixture(t, 8)
	gateway := &sts.Caller{Subject: "svc-gateway", Tenant: tenantA}
	f.policy.Grant("svc-gateway", sts.Grant{
		Tenant:        tenantA,
		Subject:       "*",
		AllowDelegate: true,
	})

	cyclic := baseClaims("user-1", f.now.Add(time.Hour))
	dup := &sts.Actor{Sub: "svc-b", Tenant: tenantA}
	inner := &sts.Actor{Sub: "svc-a", Tenant: tenantA, Actor: dup}
	outer := &sts.Actor{Sub: "svc-b", Tenant: tenantA, Actor: inner}
	cyclic.Actor = outer
	subject := token(t, f.signers["rsa"], cyclic)
	actor := token(t, f.signers["ec"], actorClaims("svc-c", f.now.Add(time.Hour)))

	_, err := f.service.Exchange(context.Background(),
		sts.ParseRequest(delegationParams(subject, actor)), gateway)
	expectErrorCode(t, err, sts.ErrAccessDenied)
}
