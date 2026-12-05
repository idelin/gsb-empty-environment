package aceoscore

import (
	"crypto/subtle"
	"math"
	"sync"
	"time"
)

// CWT claim keys registered by RFC 8392 and the ACE/OAuth extensions used by
// RFC 9200/RFC 9203.
const (
	CWTClaimIssuer       uint64 = 1 // iss (tstr)
	CWTClaimSubject      uint64 = 2 // sub (tstr)
	CWTClaimAudience     uint64 = 3 // aud (tstr or [tstr])
	CWTClaimExpiry       uint64 = 4 // exp (NumericDate)
	CWTClaimNotBefore    uint64 = 5 // nbf (NumericDate)
	CWTClaimIssuedAt     uint64 = 6 // iat (NumericDate)
	CWTClaimCTI          uint64 = 7 // cti (bstr)
	CWTClaimConfirmation uint64 = 8 // cnf (map)
	CWTClaimScope        uint64 = 9 // scope (tstr/bstr or array of tstr)
)

// Claims is the parsed and normalized CWT claims set relevant to the ACE
// OSCORE profile.
type Claims struct {
	Issuer    string
	Subject   string
	Audience  []string
	ExpiresAt *time.Time
	NotBefore *time.Time
	IssuedAt  *time.Time
	CTI       []byte
	// Scope is the raw space-delimited scope string.
	Scope string
	// Scopes is the normalized set of scope tokens.
	Scopes []string
	// Material is the parsed cnf.osc OSCORE_Input_Material, when present.
	Material *InputMaterial
	// CNF is the raw confirmation map.
	CNF map[any]any
	// Raw is the full decoded claims map.
	Raw map[any]any
}

// ParseClaims decodes a CBOR CWT claims set and extracts the ACE-relevant
// claims. The input must be the verified/decrypted CWT claims CBOR (the
// COSE protection boundary is handled by an injected CWTProtector).
func ParseClaims(cwtCBOR []byte) (*Claims, error) {
	v, err := DecodeCBOR(cwtCBOR)
	if err != nil {
		return nil, wrap(ErrMalformedToken, "decode CWT claims: %v", err)
	}
	m, err := asMap(v)
	if err != nil {
		return nil, wrap(ErrMalformedToken, "CWT claims set must be a CBOR map: %v", err)
	}
	return ClaimsFromMap(m)
}

// ClaimsFromMap builds Claims from a decoded CBOR map.
func ClaimsFromMap(m map[any]any) (*Claims, error) {
	c := &Claims{Raw: m}

	if v, ok := mapGetUint(m, CWTClaimIssuer); ok {
		s, ok := toString(v)
		if !ok {
			return nil, wrap(ErrMalformedToken, "claim iss must be a text string")
		}
		c.Issuer = s
	}
	if v, ok := mapGetUint(m, CWTClaimSubject); ok {
		s, ok := toString(v)
		if !ok {
			return nil, wrap(ErrMalformedToken, "claim sub must be a text string")
		}
		c.Subject = s
	}
	if v, ok := mapGetUint(m, CWTClaimAudience); ok {
		aud, ok := toStringList(v)
		if !ok || len(aud) == 0 {
			return nil, wrap(ErrMalformedToken, "claim aud must be a non-empty string or array")
		}
		c.Audience = aud
	}
	if v, ok := mapGetUint(m, CWTClaimExpiry); ok {
		t, err := numericDate(v)
		if err != nil {
			return nil, wrap(ErrMalformedToken, "claim exp: %v", err)
		}
		c.ExpiresAt = &t
	}
	if v, ok := mapGetUint(m, CWTClaimNotBefore); ok {
		t, err := numericDate(v)
		if err != nil {
			return nil, wrap(ErrMalformedToken, "claim nbf: %v", err)
		}
		c.NotBefore = &t
	}
	if v, ok := mapGetUint(m, CWTClaimIssuedAt); ok {
		t, err := numericDate(v)
		if err != nil {
			return nil, wrap(ErrMalformedToken, "claim iat: %v", err)
		}
		c.IssuedAt = &t
	}
	if v, ok := mapGetUint(m, CWTClaimCTI); ok {
		b, ok := toBytes(v)
		if !ok {
			return nil, wrap(ErrMalformedToken, "claim cti must be a byte string")
		}
		c.CTI = append([]byte(nil), b...)
	}
	if v, ok := mapGetUint(m, CWTClaimScope); ok {
		switch x := v.(type) {
		case string:
			c.Scope = x
		case []byte:
			c.Scope = string(x)
		case []any:
			tokens, ok := toStringList(x)
			if !ok {
				return nil, wrap(ErrMalformedToken, "claim scope must be a string or array of strings")
			}
			c.Scope = joinScopes(tokens)
		default:
			return nil, wrap(ErrMalformedToken, "claim scope has unsupported type %T", v)
		}
		c.Scopes = ScopeTokens(c.Scope)
	}
	if v, ok := mapGetUint(m, CWTClaimConfirmation); ok {
		cnf, err := asMap(v)
		if err != nil {
			return nil, wrap(ErrMalformedToken, "claim cnf must be a map")
		}
		c.CNF = cnf
		matBytes, err := extractOSC(cnf)
		if err != nil {
			return nil, err
		}
		if matBytes != nil {
			mat, err := ParseInputMaterial(matBytes)
			if err != nil {
				return nil, err
			}
			c.Material = mat
		}
	}
	return c, nil
}

// extractOSC locates the OSCORE_Input_Material inside a cnf map. The
// normative key is the integer confirmation label 4 (`osc`); the textual
// key "osc" is accepted as well. It returns the raw CBOR encoding of the
// material map (re-encoded if the decoded value is already a map).
func extractOSC(cnf map[any]any) ([]byte, error) {
	var matValue any
	found := false
	if v, ok := mapGetUint(cnf, CNFKeyOSC); ok {
		matValue, found = v, true
	}
	if !found {
		if v, ok := mapGetStringKey(cnf, "osc"); ok {
			matValue, found = v, true
		}
	}
	if !found {
		return nil, nil
	}
	switch x := matValue.(type) {
	case []byte:
		return x, nil
	case map[any]any:
		return MarshalCBOR(x)
	default:
		return nil, wrap(ErrMalformedMaterial, "cnf.osc must be an OSCORE_Input_Material map")
	}
}

func joinScopes(tokens []string) string {
	out := ""
	for i, t := range tokens {
		if i > 0 {
			out += " "
		}
		out += t
	}
	return out
}

func numericDate(v any) (time.Time, error) {
	switch x := v.(type) {
	case uint64:
		return time.Unix(int64(x), 0).UTC(), nil
	case int64:
		return time.Unix(x, 0).UTC(), nil
	case float64:
		sec := int64(math.Trunc(x))
		nsec := int64((x - float64(sec)) * 1e9)
		return time.Unix(sec, nsec).UTC(), nil
	case float32:
		return numericDate(float64(x))
	default:
		return time.Time{}, wrap(ErrMalformedToken, "NumericDate has unsupported type %T", v)
	}
}

// HasAudience reports whether the audience list contains expected using
// exact, constant-time comparison.
func (c *Claims) HasAudience(expected string) bool {
	for _, a := range c.Audience {
		if subtle.ConstantTimeCompare([]byte(a), []byte(expected)) == 1 {
			return true
		}
	}
	return false
}

// HasScope reports exact scope-token authorization.
func (c *Claims) HasScope(required string) bool {
	return ContainsScope(c.Scope, required)
}

// ValidationPolicy configures strict CWT validation. Every field is security
// relevant: the RS identifies itself via Audience and trusts only Issuer.
type ValidationPolicy struct {
	// Audience is this RS's identifier and MUST be matched by aud.
	Audience string
	// Issuer, when non-empty, MUST match iss exactly.
	Issuer string
	// Now returns the validation time; defaults to time.Now (UTC).
	Now func() time.Time
	// Leeway allows clock skew for exp/nbf checks.
	Leeway time.Duration
	// RequireNotBefore rejects tokens without nbf (default false).
	RequireNotBefore bool
	// CTIStore, when set, consumes the cti atomically to prevent replay.
	CTIStore CTIStore
	// MaterialPolicy validates the embedded OSCORE material. When nil the
	// secure default policy is used.
	MaterialPolicy *MaterialPolicy
}

func (p ValidationPolicy) now() time.Time {
	if p.Now != nil {
		return p.Now()
	}
	return time.Now().UTC()
}

func (p ValidationPolicy) materialPolicy() MaterialPolicy {
	if p.MaterialPolicy != nil {
		return *p.MaterialPolicy
	}
	return DefaultMaterialPolicy()
}

// Validate runs the full claim and material validation chain. It does not
// verify the COSE signature itself; that is the injected CWTProtector's job
// before ParseClaims is called.
func (c *Claims) Validate(policy ValidationPolicy) error {
	if policy.Audience == "" {
		return wrap(ErrConfiguration, "ValidationPolicy.Audience must be set to this RS identifier")
	}
	now := policy.now()
	leeway := policy.Leeway

	if policy.Issuer != "" {
		if c.Issuer == "" {
			return wrap(ErrMissingClaim, "CWT missing iss; expected %q", policy.Issuer)
		}
		if subtle.ConstantTimeCompare([]byte(c.Issuer), []byte(policy.Issuer)) != 1 {
			return wrap(ErrIssuerMismatch, "iss=%q does not match trusted issuer %q", c.Issuer, policy.Issuer)
		}
	}

	if len(c.Audience) == 0 {
		return wrap(ErrMissingClaim, "CWT missing aud")
	}
	if !c.HasAudience(policy.Audience) {
		return wrap(ErrAudienceMismatch, "aud=%v does not include this RS %q", c.Audience, policy.Audience)
	}

	if c.ExpiresAt == nil {
		return wrap(ErrMissingClaim, "CWT missing exp")
	} else if now.After(c.ExpiresAt.Add(leeway)) {
		return wrap(ErrTokenExpired, "token expired at %s (now %s, leeway %s)",
			c.ExpiresAt.Format(time.RFC3339), now.Format(time.RFC3339), leeway)
	}

	if c.NotBefore == nil {
		if policy.RequireNotBefore {
			return wrap(ErrMissingClaim, "CWT missing nbf")
		}
	} else if now.Add(leeway).Before(*c.NotBefore) {
		return wrap(ErrTokenNotYetValid, "token valid from %s (now %s, leeway %s)",
			c.NotBefore.Format(time.RFC3339), now.Format(time.RFC3339), leeway)
	}

	if len(c.CTI) == 0 {
		return wrap(ErrMissingClaim, "CWT missing cti")
	}
	if policy.CTIStore != nil {
		exp := time.Time{}
		if c.ExpiresAt != nil {
			exp = *c.ExpiresAt
		}
		if err := policy.CTIStore.Consume(c.CTI, exp); err != nil {
			return err
		}
	}

	if c.Material == nil {
		return wrap(ErrMissingClaim, "cnf.osc OSCORE_Input_Material missing")
	}
	if err := c.Material.Validate(policy.materialPolicy()); err != nil {
		return err
	}
	return nil
}

// CTIStore is the replay-protection boundary for CWT IDs. Implementations must
// be safe for concurrent use. Consume returns ErrCTIReplay (wrapped) when the
// CTI has already been observed.
type CTIStore interface {
	Consume(cti []byte, expiresAt time.Time) error
}

// MemoryCTIStore is an in-memory CTI replay cache with lazy expiry. It is
// suitable for a single RS process; deployments with multiple replicas should
// inject a shared store (e.g. Redis-backed) implementing CTIStore.
type MemoryCTIStore struct {
	mu    sync.Mutex
	seen  map[string]time.Time
	nowFn func() time.Time
}

// NewMemoryCTIStore creates an empty CTI store.
func NewMemoryCTIStore() *MemoryCTIStore {
	return &MemoryCTIStore{seen: make(map[string]time.Time)}
}

// SetClock overrides the clock used for expiry cleanup (tests).
func (s *MemoryCTIStore) SetClock(fn func() time.Time) { s.nowFn = fn }

func (s *MemoryCTIStore) now() time.Time {
	if s.nowFn != nil {
		return s.nowFn()
	}
	return time.Now().UTC()
}

// Consume implements CTIStore.
func (s *MemoryCTIStore) Consume(cti []byte, expiresAt time.Time) error {
	key := string(cti)
	s.mu.Lock()
	defer s.mu.Unlock()
	now := s.now()
	// Lazy purge of expired entries.
	for k, exp := range s.seen {
		if !exp.IsZero() && !exp.After(now) {
			delete(s.seen, k)
		}
	}
	if _, ok := s.seen[key]; ok {
		return wrap(ErrCTIReplay, "cti=%x has already been consumed", cti)
	}
	s.seen[key] = expiresAt
	return nil
}

// Revoke explicitly forgets/blocks a CTI. After revocation the CTI is treated
// as consumed even if it had expired.
func (s *MemoryCTIStore) Revoke(cti []byte) {
	s.mu.Lock()
	defer s.mu.Unlock()
	s.seen[string(cti)] = time.Time{} // zero time = never lazily purged
}

// Len returns the number of tracked CTIs (tests/observability).
func (s *MemoryCTIStore) Len() int {
	s.mu.Lock()
	defer s.mu.Unlock()
	return len(s.seen)
}
