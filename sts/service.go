package sts

import (
	"context"
	"crypto/rand"
	"encoding/hex"
	"strings"
	"time"
)

// Caller is the authenticated principal invoking the STS, derived from the
// transport-layer authentication (mTLS identity, authenticated session...).
type Caller struct {
	Subject string
	Tenant  string
}

// Config configures a Service.
type Config struct {
	// Issuer is placed in the iss claim of every issued token.
	Issuer string
	// Signer signs issued tokens.
	Signer Signer
	// KeyResolver verifies incoming subject and actor tokens.
	KeyResolver KeyResolver
	// Policy stores explicit delegation/impersonation grants. It may be nil
	// only when the service is never used for actor- or caller-driven flows.
	Policy Policy
	// MaxDelegationDepth bounds the number of nested act entries. Zero or
	// negative values default to 4.
	MaxDelegationDepth int
	// ExpectedAudience is required in every incoming token's aud claim.
	ExpectedAudience []string
	// ClockSkew tolerates clock differences during exp/nbf checks.
	ClockSkew time.Duration
	// Now overrides wall-clock time, primarily for tests.
	Now func() time.Time
}

// Service implements RFC 8693 token exchange with zero-trust delegation and
// strict permission attenuation.
type Service struct {
	config Config
}

// NewService validates and constructs a Service from config.
func NewService(config Config) (*Service, error) {
	if config.Issuer == "" {
		return nil, stsError(ErrServerError, "sts issuer is required")
	}
	if config.Signer == nil {
		return nil, stsError(ErrServerError, "signer is required")
	}
	if config.KeyResolver == nil {
		return nil, stsError(ErrServerError, "key resolver is required")
	}
	if config.MaxDelegationDepth <= 0 {
		config.MaxDelegationDepth = 4
	}
	if config.Now == nil {
		config.Now = func() time.Time { return time.Now().UTC() }
	}
	return &Service{config: config}, nil
}

// ExchangeResponse is the successful token exchange result.
type ExchangeResponse struct {
	// Mode is delegation, impersonation or self.
	Mode string
	// RawToken is the signed compact JWT.
	RawToken string
	// Claims are the claims embedded in RawToken.
	Claims Claims
	// IssuedTokenType is the token type URI.
	IssuedTokenType string
	// ExpiresIn is the token lifetime in seconds.
	ExpiresIn int64
}

// Exchange performs a full RFC 8693 exchange. caller may be nil for purely
// token-driven flows; delegation and impersonation require an authenticated
// caller principal.
func (s *Service) Exchange(ctx context.Context, request ExchangeRequest, caller *Caller) (*ExchangeResponse, error) {
	if err := request.Validate(); err != nil {
		return nil, err
	}

	verifyOptions := VerifyOptions{
		ExpectedAudience: s.config.ExpectedAudience,
		ClockSkew:        s.config.ClockSkew,
		Now:              s.config.Now,
	}
	subject, err := Verify(ctx, request.SubjectToken, s.config.KeyResolver, verifyOptions)
	if err != nil {
		return nil, err
	}

	var actor *VerifiedToken
	mode := ModeSelf
	if request.ActorToken != "" {
		mode = ModeDelegation
		actor, err = Verify(ctx, request.ActorToken, s.config.KeyResolver, verifyOptions)
		if err != nil {
			return nil, err
		}
	} else if caller != nil && caller.Subject != "" && caller.Subject != subject.Claims.Subject {
		mode = ModeImpersonation
	}

	subjectTenant := effectiveTenant(subject.Claims)
	var actorChain *Actor

	switch mode {
	case ModeDelegation:
		if caller == nil || caller.Subject == "" {
			return nil, stsError(ErrAccessDenied, "delegation requires an authenticated caller")
		}
		if actor == nil {
			return nil, stsError(ErrServerError, "delegation mode requires an actor token")
		}
		actorTenant := effectiveTenant(actor.Claims)
		if err := s.requireGrant(ctx, caller.Subject, actorTenant, false, nil); err != nil {
			return nil, err
		}
		if actorTenant != subjectTenant {
			return nil, stsError(ErrAccessDenied, "cross-tenant delegation is forbidden")
		}
		if tenantOfCaller(caller) != subjectTenant {
			return nil, stsError(ErrAccessDenied, "caller tenant does not match the subject token tenant")
		}
		actorChain, err = buildActorChain(actor.Claims, subject.Claims.Actor, s.config.MaxDelegationDepth)
		if err != nil {
			return nil, err
		}
	case ModeImpersonation:
		if caller == nil || caller.Subject == "" {
			return nil, stsError(ErrAccessDenied, "impersonation requires an authenticated caller")
		}
		targetSubject := request.RequestedSubject
		if targetSubject == "" {
			targetSubject = subject.Claims.Subject
		}
		if targetSubject != subject.Claims.Subject {
			return nil, stsError(ErrAccessDenied, "requested_subject does not match the subject_token subject")
		}
		if tenantOfCaller(caller) != subjectTenant {
			return nil, stsError(ErrAccessDenied, "cross-tenant impersonation is forbidden")
		}
		if err := s.requireGrant(ctx, caller.Subject, subjectTenant, true, nil); err != nil {
			return nil, err
		}
		if !s.grantPermits(ctx, caller.Subject, subjectTenant, targetSubject) {
			return nil, stsError(ErrAccessDenied, "no explicit impersonation grant for target subject")
		}
	case ModeSelf:
		if caller != nil && caller.Subject != "" && tenantOfCaller(caller) != subjectTenant {
			return nil, stsError(ErrAccessDenied, "cross-tenant subject token use is forbidden")
		}
	}

	scopes, err := attenuateScopes(subject.Claims, request.RequestedScopes)
	if err != nil {
		return nil, err
	}
	if mode == ModeImpersonation {
		grant, ok, lookupErr := s.config.Policy.GrantFor(ctx, caller.Subject, subjectTenant)
		if lookupErr != nil {
			return nil, wrapError(ErrServerError, "policy lookup failed", lookupErr)
		}
		if !ok || !scopesPermittedByGrant(grant, scopes) {
			return nil, stsError(ErrAccessDenied, "issued scope is not permitted by impersonation grant")
		}
	}
	audience, err := attenuateAudience(subject.Claims, request)
	if err != nil {
		return nil, err
	}
	expiry, err := attenuateExpiry(subject.Claims, request, s.config.Now)
	if err != nil {
		return nil, err
	}
	if err := enforceTokenType(subject.Header, request); err != nil {
		return nil, err
	}

	issuedClaims := Claims{
		Issuer:   s.config.Issuer,
		Subject:  subject.Claims.Subject,
		Audience: Audience(audience),
		Expiry:   NumericDate{Time: expiry, Valid: true},
		IssuedAt: NumericDate{Time: s.config.Now(), Valid: true},
		JWTID:    newJWTID(),
		Scope:    strings.Join(scopes, " "),
		Tenant:   subjectTenant,
		Actor:    actorChain,
	}
	raw, err := Issue(s.config.Signer, issuedClaims)
	if err != nil {
		return nil, wrapError(ErrServerError, "failed to issue token", err)
	}

	return &ExchangeResponse{
		Mode:            mode,
		RawToken:        raw,
		Claims:          issuedClaims,
		IssuedTokenType: outputTokenType(request),
		ExpiresIn:       int64(expiry.Sub(s.config.Now()).Seconds()),
	}, nil
}

func (s *Service) requireGrant(ctx context.Context, callerSub, tenant string, impersonation bool, scopes []string) error {
	if s.config.Policy == nil {
		return stsError(ErrAccessDenied, "no policy store configured")
	}
	grant, ok, err := s.config.Policy.GrantFor(ctx, callerSub, tenant)
	if err != nil {
		return wrapError(ErrServerError, "policy lookup failed", err)
	}
	if !ok {
		return stsError(ErrAccessDenied, "no grant in target tenant")
	}
	if impersonation {
		if !grant.AllowImpersonate {
			return stsError(ErrAccessDenied, "grant does not permit impersonation")
		}
		if !scopesPermittedByGrant(grant, scopes) {
			return stsError(ErrAccessDenied, "requested scope is not permitted by impersonation grant")
		}
		return nil
	}
	if !grant.AllowDelegate {
		return stsError(ErrAccessDenied, "grant does not permit delegation")
	}
	return nil
}

func (s *Service) grantPermits(ctx context.Context, callerSub, tenant, subject string) bool {
	grant, ok, err := s.config.Policy.GrantFor(ctx, callerSub, tenant)
	if err != nil || !ok {
		return false
	}
	return grantPermitsSubject(grant, subject)
}

// buildActorChain nests the actor token's subject in front of the subject
// token's existing act chain while detecting cycles and enforcing the depth
// limit. The outer caller's sub remains the new token's sub; the act chain
// only records delegated downstream identities.
func buildActorChain(actorClaims Claims, existing *Actor, maxDepth int) (*Actor, error) {
	seen := map[string]bool{}
	for chain := existing; chain != nil; chain = chain.Actor {
		key := chain.Tenant + "/" + chain.Sub
		if seen[key] {
			return nil, stsError(ErrAccessDenied, "circular delegation chain detected in subject token")
		}
		seen[key] = true
	}
	actorKey := effectiveTenant(actorClaims) + "/" + actorClaims.Subject
	if seen[actorKey] {
		return nil, stsError(ErrAccessDenied, "circular delegation detected: actor already present in chain")
	}
	for chain := actorClaims.Actor; chain != nil; chain = chain.Actor {
		key := chain.Tenant + "/" + chain.Sub
		if seen[key] || key == actorKey {
			return nil, stsError(ErrAccessDenied, "circular delegation detected across actor token chain")
		}
		seen[key] = true
	}

	newNode := &Actor{
		Sub:    actorClaims.Subject,
		Tenant: effectiveTenant(actorClaims),
		Actor:  existing,
	}
	if chainDepth(newNode) > maxDepth {
		return nil, stsError(ErrAccessDenied, "maximum delegation depth exceeded")
	}
	return newNode, nil
}

func chainDepth(chain *Actor) int {
	depth := 0
	for node := chain; node != nil; node = node.Actor {
		depth++
	}
	return depth
}

func attenuateScopes(claims Claims, requested []string) ([]string, error) {
	allowed := map[string]bool{}
	for _, scope := range claims.Scopes() {
		allowed[scope] = true
	}
	if len(requested) == 0 {
		return sortedCopy(claims.Scopes()), nil
	}
	for _, scope := range requested {
		if !allowed[scope] {
			return nil, wrapError(ErrInvalidScope, "requested scope is not held by the subject token", nil)
		}
	}
	return sortedCopy(requested), nil
}

func attenuateAudience(claims Claims, request ExchangeRequest) ([]string, error) {
	wanted := uniqueValues(request.RequestedAudiences, request.RequestedResources)
	if len(wanted) == 0 {
		return sortedCopy([]string(claims.Audience)), nil
	}
	for _, audience := range wanted {
		if !claims.Audience.Contains(audience) {
			return nil, stsError(ErrAccessDenied, "requested audience/resource exceeds the subject token audience")
		}
	}
	return sortedCopy(wanted), nil
}

func attenuateExpiry(claims Claims, request ExchangeRequest, now func() time.Time) (time.Time, error) {
	original := claims.Expiry.Time
	if !request.HasRequestedExpiry {
		return original, nil
	}
	if request.RequestedExpiry.After(original) {
		return time.Time{}, stsError(ErrAccessDenied, "requested expiry extends the subject token lifetime")
	}
	if !request.RequestedExpiry.After(now()) {
		return time.Time{}, stsError(ErrInvalidRequest, "requested expiry is in the past")
	}
	return request.RequestedExpiry, nil
}

func enforceTokenType(header Header, request ExchangeRequest) error {
	requested := request.RequestedTokenType
	if requested == "" {
		return nil
	}
	original := request.SubjectTokenType
	if requested != original {
		return stsError(ErrUnsupportedTokenType, "illegal token type switch: requested type must match subject token type")
	}
	return nil
}

func outputTokenType(request ExchangeRequest) string {
	if request.RequestedTokenType != "" {
		return request.RequestedTokenType
	}
	return request.SubjectTokenType
}

func effectiveTenant(claims Claims) string {
	if claims.Tenant != "" {
		return claims.Tenant
	}
	return claims.Issuer
}

func tenantOfCaller(caller *Caller) string {
	if caller == nil {
		return ""
	}
	if caller.Tenant != "" {
		return caller.Tenant
	}
	return caller.Subject
}

func newJWTID() string {
	raw := make([]byte, 16)
	if _, err := rand.Read(raw); err != nil {
		return time.Now().UTC().Format(time.RFC3339Nano)
	}
	return hex.EncodeToString(raw)
}
