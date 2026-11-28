package federation

import (
	"errors"
	"time"
)

var (
	ErrInvalidToken         = errors.New("federation: invalid entity statement")
	ErrInvalidHeader        = errors.New("federation: invalid JWT header")
	ErrInvalidSignature     = errors.New("federation: invalid JWT signature")
	ErrUntrustedKey         = errors.New("federation: untrusted signing key")
	ErrExpired              = errors.New("federation: statement expired")
	ErrNotYetValid          = errors.New("federation: statement is not yet valid")
	ErrTrustPathNotFound    = errors.New("federation: trust path not found")
	ErrCycle                = errors.New("federation: cycle in trust path")
	ErrMaxPathLength        = errors.New("federation: maximum path length exceeded")
	ErrNamingConstraint     = errors.New("federation: naming constraint violated")
	ErrPolicyConflict       = errors.New("federation: metadata policy conflict")
	ErrMetadataViolation    = errors.New("federation: metadata violates policy")
	ErrInvalidTrustAnchor   = errors.New("federation: invalid trust anchor")
	ErrUnsupportedAlgorithm = errors.New("federation: unsupported JWT algorithm")
)

// JWTHeader is the protected JOSE header of an entity statement.
type JWTHeader struct {
	Algorithm string   `json:"alg"`
	Type      string   `json:"typ"`
	KeyID     string   `json:"kid,omitempty"`
	Critical  []string `json:"crit,omitempty"`
	B64       *bool    `json:"b64,omitempty"`
}

// JWK is the public subset of a JSON Web Key needed for JWT verification.
type JWK struct {
	KeyType      string   `json:"kty"`
	KeyID        string   `json:"kid,omitempty"`
	Use          string   `json:"use,omitempty"`
	Algorithm    string   `json:"alg,omitempty"`
	Curve        string   `json:"crv,omitempty"`
	Modulus      string   `json:"n,omitempty"`
	Exponent     string   `json:"e,omitempty"`
	X            string   `json:"x,omitempty"`
	Y            string   `json:"y,omitempty"`
	Certificates []string `json:"x5c,omitempty"`
}

// JWKS is a JSON Web Key Set.
type JWKS struct {
	Keys []JWK `json:"keys"`
}

// Outside of a trust chain an entity statement is either an Entity
// Configuration (iss == sub) or a Subordinate Statement (iss != sub).
type EntityStatement struct {
	Issuer         string         `json:"iss"`
	Subject        string         `json:"sub"`
	IssuedAt       int64          `json:"iat"`
	ExpiresAt      int64          `json:"exp"`
	JWKS           *JWKS          `json:"jwks,omitempty"`
	AuthorityHints []string       `json:"authority_hints,omitempty"`
	Metadata       map[string]any `json:"metadata,omitempty"`
	MetadataPolicy map[string]any `json:"metadata_policy,omitempty"`
	Constraints    *Constraints   `json:"constraints,omitempty"`
}

// IsEntityConfiguration reports whether the statement is self-issued.
func (s *EntityStatement) IsEntityConfiguration() bool {
	return s != nil && s.Issuer == s.Subject
}

// IsSubordinateStatement reports whether the statement is issued by a superior
// about a different subject.
func (s *EntityStatement) IsSubordinateStatement() bool {
	return s != nil && s.Issuer != s.Subject
}

// Constraints contains the federation constraints relevant to a trust path.
type Constraints struct {
	MaxPathLength     *int               `json:"max_path_length,omitempty"`
	NamingConstraints *NamingConstraints `json:"naming_constraints,omitempty"`
}

// NamingConstraints limits entity identifiers below a statement issuer.
type NamingConstraints struct {
	Permitted []string `json:"permitted,omitempty"`
	Excluded  []string `json:"excluded,omitempty"`
}

// ParsedStatement is a structurally validated entity statement JWT. Its
// cryptographic signature is intentionally not checked until a trust path is
// resolved, because the applicable key set is contextual.
type ParsedStatement struct {
	Token     string
	Header    JWTHeader
	Claims    *EntityStatement
	payload   []byte
	signedIn  []byte
	signature []byte
}

// TrustAnchorSet maps a trust anchor entity identifier to its locally pinned
// signing keys. The pinned keys, not keys embedded in the downloaded Entity
// Configuration, are authoritative.
type TrustAnchorSet map[string]JWKS

// TrustChain is a fully verified chain. Entities are ordered from the Trust
// Anchor to the leaf, and SubordinateStatements[i] is the statement issued by
// Entities[i] for Entities[i+1].
type TrustChain struct {
	LeafEntityID          string
	TrustAnchorID         string
	Entities              []*ParsedStatement
	SubordinateStatements []*ParsedStatement
	MergedPolicy          MetadataPolicy
	Metadata              map[string]any
}

// EntityIDs returns the verified entity identifiers from Trust Anchor to leaf.
func (c *TrustChain) EntityIDs() []string {
	if c == nil {
		return nil
	}
	ids := make([]string, len(c.Entities))
	for i, entity := range c.Entities {
		ids[i] = entity.Claims.Subject
	}
	return ids
}

// MetadataFor returns a defensive copy of the verified metadata for one
// metadata type, such as "openid_relying_party".
func (c *TrustChain) MetadataFor(entityType string) (map[string]any, error) {
	if c == nil {
		return nil, errors.New("federation: nil trust chain")
	}
	value, ok := c.Metadata[entityType]
	if !ok {
		return nil, nil
	}
	metadata, ok := value.(map[string]any)
	if !ok {
		return nil, errors.New("federation: metadata type is not an object")
	}
	return cloneStringMap(metadata), nil
}

// PolicyFor returns the effective metadata policy for one metadata type.
func (c *TrustChain) PolicyFor(entityType string) map[string]Policy {
	if c == nil {
		return nil
	}
	rules := c.MergedPolicy[entityType]
	if rules == nil {
		return nil
	}
	out := make(map[string]Policy, len(rules))
	for parameter, rule := range rules {
		out[parameter] = rule.clone()
	}
	return out
}

// ResolverOptions controls time and defensive limits for trust path
// resolution.
type ResolverOptions struct {
	Now            time.Time
	ClockSkew      time.Duration
	MaxChainLength int
}

// Option customises a Resolver.
type Option func(*ResolverOptions) error

// WithNow fixes the verifier clock. It is useful for offline and reproducible
// validation.
func WithNow(now time.Time) Option {
	return func(options *ResolverOptions) error {
		options.Now = now
		return nil
	}
}

// WithClockSkew permits a bounded amount of clock skew for iat checks.
func WithClockSkew(skew time.Duration) Option {
	return func(options *ResolverOptions) error {
		if skew < 0 {
			return errors.New("federation: clock skew cannot be negative")
		}
		options.ClockSkew = skew
		return nil
	}
}

// WithMaxChainLength sets a defensive upper bound on the number of entities
// considered during one resolution. The protocol's constraints.max_path_length
// is enforced independently.
func WithMaxChainLength(max int) Option {
	return func(options *ResolverOptions) error {
		if max < 1 {
			return errors.New("federation: max chain length must be positive")
		}
		options.MaxChainLength = max
		return nil
	}
}

func applyOptions(options ...Option) (ResolverOptions, error) {
	result := ResolverOptions{MaxChainLength: 32}
	for _, option := range options {
		if option == nil {
			continue
		}
		if err := option(&result); err != nil {
			return ResolverOptions{}, err
		}
	}
	if result.Now.IsZero() {
		result.Now = time.Now()
	}
	return result, nil
}
