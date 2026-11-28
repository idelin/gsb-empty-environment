package ldapguard

import (
	"errors"
	"fmt"
	"strings"
)

var (
	// ErrAnonymousBind indicates an anonymous bind attempt
	// (empty DN + empty password, or the SASL ANONYMOUS mechanism).
	ErrAnonymousBind = errors.New("ldapguard: anonymous bind rejected")
	// ErrUnauthenticatedBind indicates an RFC 4513 unauthenticated bind:
	// a non-empty DN with an empty simple password.
	ErrUnauthenticatedBind = errors.New("ldapguard: unauthenticated bind (non-empty DN, empty password) rejected")
	// ErrVersionDowngrade indicates an LDAP version other than 3.
	ErrVersionDowngrade = errors.New("ldapguard: LDAP version downgrade rejected (version 3 required)")
	// ErrWeakAuthentication indicates authentication weaker than policy:
	// cleartext simple bind without TLS, or a non-whitelisted SASL mechanism.
	ErrWeakAuthentication = errors.New("ldapguard: weak authentication mechanism rejected by policy")
	// ErrDeniedSubtree indicates a search base inside a denied subtree.
	ErrDeniedSubtree = errors.New("ldapguard: search base object is inside a denied subtree")
	// ErrSensitiveAttribute indicates enumeration or retrieval of a
	// sensitive attribute such as a password hash.
	ErrSensitiveAttribute = errors.New("ldapguard: access to sensitive attribute rejected")
)

// Policy configures the gateway security checks.
type Policy struct {
	// RequireStrongAuth rejects cleartext simple binds (unless TLSActive)
	// and SASL mechanisms outside AllowedSASLMechanisms.
	RequireStrongAuth bool
	// TLSActive marks whether the client connection is protected by TLS.
	TLSActive bool
	// AllowedSASLMechanisms is the SASL mechanism whitelist (case
	// insensitive), consulted when RequireStrongAuth is set.
	AllowedSASLMechanisms []string
	// DeniedSubtrees lists DNs whose subtrees may not be searched.
	// Entries are normalized with the RFC 4514 canonicalizer, so hex
	// escapes, case, whitespace and multi-valued RDN reordering cannot
	// be used to evade the list.
	DeniedSubtrees []string
	// SensitiveAttributes lists attributes (case insensitive) that may
	// not appear in search filters or requested attribute lists.
	SensitiveAttributes []string
}

// DefaultPolicy returns a strict baseline policy: strong authentication
// required, GSSAPI/GSS-SPNEGO/EXTERNAL whitelisted, and common password
// attributes marked sensitive.
func DefaultPolicy() *Policy {
	return &Policy{
		RequireStrongAuth:     true,
		TLSActive:             false,
		AllowedSASLMechanisms: []string{"GSSAPI", "GSS-SPNEGO", "EXTERNAL"},
		SensitiveAttributes: []string{
			"userpassword", "unicodepwd", "ntpwdhistory", "lmpwdhistory",
			"sambantpassword", "sambalmpassword", "krbkey", "authpassword",
			"userpkcs12", "ms-mcs-admpwd", "msds-mdmmpassword",
		},
	}
}

// CheckMessage dispatches policy checks for the decoded protocol
// operation. Operations other than Bind/Search need no check here.
func (p *Policy) CheckMessage(m *Message) error {
	switch op := m.Op.(type) {
	case *BindRequest:
		return p.CheckBind(op)
	case *SearchRequest:
		return p.CheckSearch(op)
	}
	return nil
}

// CheckBind enforces authentication policy on a decoded BindRequest.
func (p *Policy) CheckBind(r *BindRequest) error {
	if r.Version != 3 {
		return fmt.Errorf("%w: got version %d", ErrVersionDowngrade, r.Version)
	}
	switch r.AuthChoice {
	case AuthSimple:
		if r.Name == "" && len(r.Password) == 0 {
			return ErrAnonymousBind
		}
		if len(r.Password) == 0 {
			return fmt.Errorf("%w: dn %q", ErrUnauthenticatedBind, r.Name)
		}
		if p.RequireStrongAuth && !p.TLSActive {
			return fmt.Errorf("%w: cleartext simple bind requires TLS", ErrWeakAuthentication)
		}
		return nil
	case AuthSASL:
		mech := strings.ToUpper(strings.TrimSpace(r.SASLMechanism))
		if mech == "" {
			return fmt.Errorf("%w: empty SASL mechanism", ErrMalformed)
		}
		if mech == "ANONYMOUS" {
			return ErrAnonymousBind
		}
		// Cleartext-password mechanisms are never acceptable off-TLS.
		if (mech == "PLAIN" || mech == "LOGIN") && !p.TLSActive {
			return fmt.Errorf("%w: SASL %s exposes cleartext password without TLS", ErrWeakAuthentication, mech)
		}
		if p.RequireStrongAuth && !p.saslAllowed(mech) {
			return fmt.Errorf("%w: SASL mechanism %q not whitelisted", ErrWeakAuthentication, mech)
		}
		return nil
	}
	return fmt.Errorf("%w: unknown authentication choice %d", ErrMalformed, r.AuthChoice)
}

func (p *Policy) saslAllowed(mech string) bool {
	for _, m := range p.AllowedSASLMechanisms {
		if strings.EqualFold(strings.TrimSpace(m), mech) {
			return true
		}
	}
	return false
}

// CheckSearch enforces subtree and attribute policy on a decoded
// SearchRequest.
func (p *Policy) CheckSearch(r *SearchRequest) error {
	base, err := ParseDN(r.BaseObject)
	if err != nil {
		return err
	}
	for _, ds := range p.DeniedSubtrees {
		denied, err := ParseDN(ds)
		if err != nil {
			return fmt.Errorf("%w: invalid denied subtree %q: %v", ErrMalformed, ds, err)
		}
		if base.IsWithin(denied) {
			return fmt.Errorf("%w: %q is within denied subtree %q",
				ErrDeniedSubtree, base.Canonical(), denied.Canonical())
		}
	}

	sensitive := p.sensitiveSet()
	for _, attr := range r.Attributes {
		if attr == "*" || attr == "+" {
			continue
		}
		if sensitive[attrKey(attr)] {
			return fmt.Errorf("%w: requested attribute %q", ErrSensitiveAttribute, attr)
		}
	}

	var walkErr error
	WalkFilter(r.Filter, func(f Filter) bool {
		attr := filterAttribute(f)
		if attr == "" {
			return true
		}
		if sensitive[attrKey(attr)] {
			walkErr = fmt.Errorf("%w: filter references %q", ErrSensitiveAttribute, attr)
			return false
		}
		return true
	})
	return walkErr
}

func (p *Policy) sensitiveSet() map[string]bool {
	set := make(map[string]bool, len(p.SensitiveAttributes))
	for _, a := range p.SensitiveAttributes {
		set[attrKey(a)] = true
	}
	return set
}

// attrKey normalizes an attribute description for comparison: lowercase,
// trimmed, options stripped.
func attrKey(attr string) string {
	base := strings.SplitN(strings.TrimSpace(attr), ";", 2)[0]
	return strings.ToLower(base)
}
