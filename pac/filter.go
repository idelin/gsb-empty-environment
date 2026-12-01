package pac

import "fmt"

// SIDSource identifies which auxiliary SID list a decision came from.
type SIDSource string

const (
	// SIDSourceExtra is KERB_VALIDATION_INFO.ExtraSids (full SIDs).
	SIDSourceExtra SIDSource = "ExtraSids"
	// SIDSourceResource is KERB_VALIDATION_INFO.ResourceGroupIds expanded with
	// ResourceGroupDomainSid.
	SIDSourceResource SIDSource = "ResourceGroupIds"
)

// SIDDecision is the per-SID result of the cross-domain filter.
type SIDDecision struct {
	Source     SIDSource
	SID        *SID
	Attributes uint32
	Allowed    bool
	// Reason is the rejection sentinel chain when Allowed is false.
	Reason error
}

// SIDFilterPolicy is the cross-domain SID filtering policy applied to
// ExtraSids and ResourceGroupIds.
//
// TrustedPrefixes contains canonical domain-prefix strings (see
// SID.DomainPrefix), for example "S-1-5-21-1000-2000-3000" for the
// authenticating domain and the prefixes of explicitly trusted domains and
// forests. The PAC's own logon domain is added automatically by Verify.
//
// When BlockPrivilegedRIDs is true (the secure default), any auxiliary SID
// carrying a well-known administrative RID (512 Domain Admins, 519 Enterprise
// Admins, 544 Builtin Administrators, ...) is rejected even if its prefix is
// trusted: such groups must be carried by the signed primary GroupIds list, not
// injected through a cross-domain auxiliary list.
type SIDFilterPolicy struct {
	TrustedPrefixes     map[string]struct{}
	BlockPrivilegedRIDs bool
	PrivilegedRIDs      map[uint32]struct{}
}

// DefaultSIDFilterPolicy returns the strict filtering policy used by Verify
// when none is supplied: privileged RIDs are blocked and no domain prefix is
// trusted beyond the PAC's own logon domain.
func DefaultSIDFilterPolicy() *SIDFilterPolicy {
	rids := make(map[uint32]struct{}, len(privilegedRIDs))
	for rid := range privilegedRIDs {
		rids[rid] = struct{}{}
	}
	return &SIDFilterPolicy{
		TrustedPrefixes:     make(map[string]struct{}),
		BlockPrivilegedRIDs: true,
		PrivilegedRIDs:      rids,
	}
}

// TrustPrefix adds a trusted domain prefix and returns the policy for chaining.
func (p *SIDFilterPolicy) TrustPrefix(prefix string) *SIDFilterPolicy {
	if p.TrustedPrefixes == nil {
		p.TrustedPrefixes = make(map[string]struct{})
	}
	p.TrustedPrefixes[prefix] = struct{}{}
	return p
}

// TrustDomain adds the DomainPrefix of a trusted domain SID.
func (p *SIDFilterPolicy) TrustDomain(domain *SID) *SIDFilterPolicy {
	if domain != nil {
		// A domain SID such as S-1-5-21-A-B-C is itself the prefix of every
		// principal/group SID in that domain (which append a RID).
		p.TrustPrefix(domain.String())
	}
	return p
}

// Check evaluates one auxiliary SID and returns a decision. A nil policy
// allows everything (callers normally use DefaultSIDFilterPolicy).
func (p *SIDFilterPolicy) Check(sid *SID, source SIDSource, attributes uint32) SIDDecision {
	decision := SIDDecision{Source: source, SID: sid, Attributes: attributes}
	if p == nil || sid == nil {
		decision.Allowed = p == nil
		if sid == nil && p != nil {
			decision.Allowed = false
			decision.Reason = fmt.Errorf("%w: nil SID", ErrSIDFilter)
		}
		return decision
	}

	prefix := sid.DomainPrefix()
	if _, trusted := p.TrustedPrefixes[prefix]; !trusted {
		decision.Reason = fmt.Errorf("%w: %s (prefix %s) from %s is not in the trusted domain set",
			ErrUntrustedPrefix, sid.String(), prefix, source)
		return decision
	}

	if p.BlockPrivilegedRIDs {
		if _, privileged := p.PrivilegedRIDs[sid.RID()]; privileged {
			decision.Reason = fmt.Errorf("%w: %s carries privileged RID %d in %s",
				ErrPrivilegedRID, sid.String(), sid.RID(), source)
			return decision
		}
	}

	decision.Allowed = true
	return decision
}

// checkAll filters a slice of SIDs and returns the decisions plus the first
// denial error (wrapping ErrSIDFilter).
func checkAll(policy *SIDFilterPolicy, source SIDSource, entries []SIDAndAttributes) ([]SIDDecision, error) {
	decisions := make([]SIDDecision, 0, len(entries))
	for _, entry := range entries {
		decision := policy.Check(entry.SID, source, entry.Attributes)
		decisions = append(decisions, decision)
		if !decision.Allowed {
			// Return the decision reason (which wraps ErrUntrustedPrefix or
			// ErrPrivilegedRID); Verify joins it with ErrSIDFilter.
			return decisions, decision.Reason
		}
	}
	return decisions, nil
}

// checkResourceRIDs expands ResourceGroupIds RIDs against the resource domain
// SID and filters the resulting full SIDs.
func checkResourceRIDs(policy *SIDFilterPolicy, resourceDomain *SID, groups []GroupMembership) ([]SIDDecision, error) {
	decisions := make([]SIDDecision, 0, len(groups))
	for _, group := range groups {
		sid := SIDFromDomainRID(resourceDomain, group.RID)
		decision := policy.Check(sid, SIDSourceResource, group.Attributes)
		decisions = append(decisions, decision)
		if !decision.Allowed {
			return decisions, decision.Reason
		}
	}
	return decisions, nil
}
