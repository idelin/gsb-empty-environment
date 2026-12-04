package sts

import (
	"context"
	"sort"
)

// Grant is an explicit policy permitting a caller to act in a target tenant.
// Delegation requires AllowDelegation; impersonation requires
// AllowImpersonation plus an explicit target subject (or "*" wildcard).
type Grant struct {
	Tenant            string
	Subject           string
	AllowImpersonate  bool
	AllowDelegate     bool
	ImpersonateScopes []string
}

// Policy resolves caller grants. Implementations must scope every grant to a
// tenant so that cross-tenant policy lookup cannot succeed.
type Policy interface {
	GrantFor(ctx context.Context, callerSub, targetTenant string) (Grant, bool, error)
}

// MemoryPolicy is an in-memory Policy implementation suitable for tests and
// single-process deployments.
type MemoryPolicy struct {
	grants map[string][]Grant
}

// NewMemoryPolicy creates an empty in-memory policy store.
func NewMemoryPolicy() *MemoryPolicy {
	return &MemoryPolicy{grants: map[string][]Grant{}}
}

// Grant adds or replaces the grant identified by caller subject and tenant.
func (p *MemoryPolicy) Grant(callerSub string, grant Grant) {
	key := callerSub
	existing := p.grants[key]
	for index, current := range existing {
		if current.Tenant == grant.Tenant && current.Subject == grant.Subject {
			existing[index] = grant
			p.grants[key] = existing
			return
		}
	}
	p.grants[key] = append(existing, grant)
}

// GrantFor implements Policy and only returns grants for the requested
// tenant, enforcing tenant isolation at lookup time.
func (p *MemoryPolicy) GrantFor(_ context.Context, callerSub, targetTenant string) (Grant, bool, error) {
	for _, grant := range p.grants[callerSub] {
		if grant.Tenant == targetTenant {
			return grant, true, nil
		}
	}
	return Grant{}, false, nil
}

// grantPermitsSubject reports whether grant authorizes impersonation of
// subject. Exact matches are required except for the explicit "*" wildcard.
func grantPermitsSubject(grant Grant, subject string) bool {
	if !grant.AllowImpersonate {
		return false
	}
	if grant.Subject == "*" {
		return true
	}
	return grant.Subject == subject
}

// scopesPermittedByGrant reports whether every requested scope is explicitly
// listed on the impersonation grant. An empty grant scope list denies all
// scopes; callers can include "*" to allow any scope the subject token holds.
func scopesPermittedByGrant(grant Grant, requested []string) bool {
	if len(requested) == 0 {
		return true
	}
	allowed := make(map[string]bool, len(grant.ImpersonateScopes))
	for _, scope := range grant.ImpersonateScopes {
		allowed[scope] = true
	}
	for _, scope := range requested {
		if !allowed[scope] && !allowed["*"] {
			return false
		}
	}
	return true
}

// sortedCopy returns a deterministic copy of scopes without duplicates.
func sortedCopy(scopes []string) []string {
	if len(scopes) == 0 {
		return nil
	}
	seen := map[string]bool{}
	result := make([]string, 0, len(scopes))
	for _, scope := range scopes {
		if scope == "" || seen[scope] {
			continue
		}
		seen[scope] = true
		result = append(result, scope)
	}
	sort.Strings(result)
	return result
}
