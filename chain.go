package federation

import (
	"errors"
	"fmt"
	"net/url"
	"strings"
	"time"
)

// Resolver validates offline entity statement collections against a set of
// locally pinned trust anchors.
type Resolver struct {
	anchors TrustAnchorSet
	options ResolverOptions
}

// NewResolver creates a trust chain resolver.
func NewResolver(anchors TrustAnchorSet, options ...Option) (*Resolver, error) {
	config, err := applyOptions(options...)
	if err != nil {
		return nil, err
	}
	if len(anchors) == 0 {
		return nil, fmt.Errorf("%w: no trust anchors configured", ErrInvalidTrustAnchor)
	}
	for entityID, keys := range anchors {
		if strings.TrimSpace(entityID) == "" {
			return nil, fmt.Errorf("%w: empty trust anchor identifier", ErrInvalidTrustAnchor)
		}
		if len(keys.Keys) == 0 {
			return nil, fmt.Errorf("%w: trust anchor %q has no keys", ErrInvalidTrustAnchor, entityID)
		}
	}
	copiedAnchors := make(TrustAnchorSet, len(anchors))
	for entityID, keys := range anchors {
		copiedAnchors[entityID] = cloneJWKS(keys)
	}
	return &Resolver{anchors: copiedAnchors, options: config}, nil
}

// Resolve parses and resolves a collection of entity statement JWTs.
func (r *Resolver) Resolve(leafEntityID string, tokens []string) (*TrustChain, error) {
	statements, err := ParseEntityStatements(tokens)
	if err != nil {
		return nil, err
	}
	return r.ResolveStatements(leafEntityID, statements)
}

// ResolveStatements resolves already parsed statements.
func (r *Resolver) ResolveStatements(leafEntityID string, statements []*ParsedStatement) (*TrustChain, error) {
	if r == nil {
		return nil, errors.New("federation: nil resolver")
	}
	if leafEntityID == "" {
		return nil, fmt.Errorf("%w: empty leaf entity identifier", ErrTrustPathNotFound)
	}
	catalog, err := newStatementCatalog(statements)
	if err != nil {
		return nil, err
	}
	state := &walkState{
		resolver: r,
		catalog:  catalog,
	}
	chain, err := state.walk(leafEntityID, make(map[string]bool), nil, nil)
	if err == nil {
		return chain, nil
	}
	if state.bestErr != nil {
		return nil, state.bestErr
	}
	if state.cycleErr != nil {
		return nil, state.cycleErr
	}
	return nil, err
}

// ResolveTrustChain is a convenience wrapper around Resolver.
func ResolveTrustChain(leafEntityID string, tokens []string, anchors TrustAnchorSet, options ...Option) (*TrustChain, error) {
	resolver, err := NewResolver(anchors, options...)
	if err != nil {
		return nil, err
	}
	return resolver.Resolve(leafEntityID, tokens)
}

// ResolveParsedTrustChain resolves statements that have already been parsed.
func ResolveParsedTrustChain(leafEntityID string, statements []*ParsedStatement, anchors TrustAnchorSet, options ...Option) (*TrustChain, error) {
	resolver, err := NewResolver(anchors, options...)
	if err != nil {
		return nil, err
	}
	return resolver.ResolveStatements(leafEntityID, statements)
}

type statementCatalog struct {
	entities     map[string]*ParsedStatement
	subordinates map[string]map[string]*ParsedStatement
}

func newStatementCatalog(statements []*ParsedStatement) (*statementCatalog, error) {
	catalog := &statementCatalog{
		entities:     make(map[string]*ParsedStatement),
		subordinates: make(map[string]map[string]*ParsedStatement),
	}
	for index, statement := range statements {
		if statement == nil || statement.Claims == nil {
			return nil, fmt.Errorf("statement %d: %w: nil statement", index, ErrInvalidToken)
		}
		claims := statement.Claims
		if claims.Issuer == claims.Subject {
			if prior, exists := catalog.entities[claims.Subject]; exists {
				if prior.Token == statement.Token {
					continue
				}
				return nil, fmt.Errorf("%w: duplicate Entity Configuration for %q", ErrInvalidToken, prior.Claims.Subject)
			}
			catalog.entities[claims.Subject] = statement
			continue
		}
		if catalog.subordinates[claims.Issuer] == nil {
			catalog.subordinates[claims.Issuer] = make(map[string]*ParsedStatement)
		}
		if prior, exists := catalog.subordinates[claims.Issuer][claims.Subject]; exists {
			if prior.Token == statement.Token {
				continue
			}
			return nil, fmt.Errorf("%w: duplicate Subordinate Statement %q -> %q", ErrInvalidToken, claims.Issuer, claims.Subject)
		}
		catalog.subordinates[claims.Issuer][claims.Subject] = statement
	}
	return catalog, nil
}

type walkState struct {
	resolver *Resolver
	catalog  *statementCatalog
	bestErr  error
	cycleErr error
}

func (s *walkState) walk(
	currentID string,
	path map[string]bool,
	ancestors []*ParsedStatement,
	links []*ParsedStatement,
) (*TrustChain, error) {
	if len(ancestors)+1 > s.resolver.options.MaxChainLength {
		err := fmt.Errorf("%w: more than %d entities", ErrMaxPathLength, s.resolver.options.MaxChainLength)
		if s.bestErr == nil {
			s.bestErr = err
		}
		return nil, err
	}
	if path[currentID] {
		err := fmt.Errorf("%w: entity %q appears twice", ErrCycle, currentID)
		if s.cycleErr == nil {
			s.cycleErr = err
		}
		return nil, err
	}

	entity, ok := s.catalog.entities[currentID]
	if !ok {
		return nil, fmt.Errorf("%w: missing Entity Configuration for %q", ErrTrustPathNotFound, currentID)
	}
	path[currentID] = true
	defer delete(path, currentID)

	entitiesUp := appendStatement(ancestors, entity)

	if _, isAnchor := s.resolver.anchors[currentID]; isAnchor {
		entities := reverseStatements(entitiesUp)
		statements := reverseStatements(links)
		chain, err := s.validateCandidate(entities, statements)
		if err == nil {
			return chain, nil
		}
		if s.bestErr == nil {
			s.bestErr = err
		}
		return nil, err
	}

	if len(entity.Claims.AuthorityHints) == 0 {
		return nil, fmt.Errorf("%w: %q has no authority_hints and is not a trust anchor", ErrTrustPathNotFound, currentID)
	}

	var lastErr error
	for _, hint := range entity.Claims.AuthorityHints {
		if path[hint] {
			err := fmt.Errorf("%w: %q points back to %q", ErrCycle, currentID, hint)
			if s.cycleErr == nil {
				s.cycleErr = err
			}
			lastErr = err
			continue
		}
		statement, exists := s.catalog.subordinates[hint][currentID]
		if !exists {
			lastErr = fmt.Errorf("%w: missing Subordinate Statement %q -> %q", ErrTrustPathNotFound, hint, currentID)
			continue
		}
		if _, exists := s.catalog.entities[hint]; !exists {
			lastErr = fmt.Errorf("%w: missing Entity Configuration for authority %q", ErrTrustPathNotFound, hint)
			continue
		}
		chain, err := s.walk(hint, path, entitiesUp, appendStatement(links, statement))
		if err == nil {
			return chain, nil
		}
		lastErr = err
	}
	if lastErr == nil {
		lastErr = fmt.Errorf("%w: no usable authority hint for %q", ErrTrustPathNotFound, currentID)
	}
	return nil, lastErr
}

func (s *walkState) validateCandidate(entities, statements []*ParsedStatement) (*TrustChain, error) {
	if len(entities) == 0 || len(statements)+1 != len(entities) {
		return nil, fmt.Errorf("%w: malformed chain topology", ErrTrustPathNotFound)
	}
	anchorID := entities[0].Claims.Subject
	anchorKeys, ok := s.resolver.anchors[anchorID]
	if !ok {
		return nil, fmt.Errorf("%w: %q is not a configured trust anchor", ErrInvalidTrustAnchor, anchorID)
	}

	for _, entity := range entities {
		if err := validateStatementTime(entity, s.resolver.options.Now, s.resolver.options.ClockSkew); err != nil {
			return nil, fmt.Errorf("entity configuration %q: %w", entity.Claims.Subject, err)
		}
	}
	for _, statement := range statements {
		if err := validateStatementTime(statement, s.resolver.options.Now, s.resolver.options.ClockSkew); err != nil {
			return nil, fmt.Errorf("subordinate statement %q -> %q: %w", statement.Claims.Issuer, statement.Claims.Subject, err)
		}
	}

	trustedKeys := cloneJWKS(anchorKeys)
	for i, entity := range entities {
		if err := entity.VerifySignature(&trustedKeys); err != nil {
			return nil, fmt.Errorf("entity configuration %q is not signed by an endorsed key: %w", entity.Claims.Subject, err)
		}
		if i > 0 && !jwksCovers(trustedKeys, entity.Claims.JWKS) {
			return nil, fmt.Errorf("%w: Entity Configuration %q declares keys not endorsed by its parent", ErrUntrustedKey, entity.Claims.Subject)
		}
		if i >= len(statements) {
			continue
		}

		statement := statements[i]
		child := entities[i+1]
		if statement.Claims.Issuer != entity.Claims.Subject {
			return nil, fmt.Errorf("%w: statement issuer %q does not match chain entity %q", ErrInvalidToken, statement.Claims.Issuer, entity.Claims.Subject)
		}
		if statement.Claims.Subject != child.Claims.Subject {
			return nil, fmt.Errorf("%w: statement subject %q does not match chain entity %q", ErrInvalidToken, statement.Claims.Subject, child.Claims.Subject)
		}
		if err := statement.VerifySignature(&trustedKeys); err != nil {
			return nil, fmt.Errorf("subordinate statement %q -> %q is not signed by the parent: %w", statement.Claims.Issuer, statement.Claims.Subject, err)
		}
		trustedKeys = cloneJWKS(*statement.Claims.JWKS)
	}

	if err := validatePathConstraints(entities, statements); err != nil {
		return nil, err
	}

	policyLevels := make([]map[string]any, 0, len(entities)+len(statements))
	for i, entity := range entities {
		if len(entity.Claims.MetadataPolicy) != 0 {
			policyLevels = append(policyLevels, entity.Claims.MetadataPolicy)
		}
		if i < len(statements) && len(statements[i].Claims.MetadataPolicy) != 0 {
			policyLevels = append(policyLevels, statements[i].Claims.MetadataPolicy)
		}
	}
	mergedPolicy, err := MergeMetadataPolicies(policyLevels)
	if err != nil {
		return nil, err
	}
	leaf := entities[len(entities)-1]
	metadata, err := ApplyMetadataPolicy(leaf.Claims.Metadata, mergedPolicy)
	if err != nil {
		return nil, fmt.Errorf("leaf entity %q: %w", leaf.Claims.Subject, err)
	}

	return &TrustChain{
		LeafEntityID:          leaf.Claims.Subject,
		TrustAnchorID:         anchorID,
		Entities:              entities,
		SubordinateStatements: statements,
		MergedPolicy:          mergedPolicy,
		Metadata:              metadata,
	}, nil
}

func validateStatementTime(statement *ParsedStatement, now time.Time, skew time.Duration) error {
	claims := statement.Claims
	if claims.ExpiresAt <= claims.IssuedAt {
		return fmt.Errorf("%w: exp must be later than iat", ErrInvalidToken)
	}
	if claims.IssuedAt > now.Add(skew).Unix() {
		return fmt.Errorf("%w: iat %d is in the future", ErrNotYetValid, claims.IssuedAt)
	}
	if claims.ExpiresAt <= now.Unix() {
		return fmt.Errorf("%w: exp %d has passed", ErrExpired, claims.ExpiresAt)
	}
	return nil
}

func validatePathConstraints(entities, statements []*ParsedStatement) error {
	for i, entity := range entities {
		if constraints := entity.Claims.Constraints; constraints != nil {
			if constraints.MaxPathLength != nil {
				required := len(entities) - i - 2
				if required < 0 {
					required = 0
				}
				if *constraints.MaxPathLength < required {
					return fmt.Errorf("%w: %q allows %d intermediates but path has %d", ErrMaxPathLength, entity.Claims.Subject, *constraints.MaxPathLength, required)
				}
			}
			if constraints.NamingConstraints != nil {
				for j := i + 1; j < len(entities); j++ {
					if err := validateNamingConstraints(entities[j].Claims.Subject, constraints.NamingConstraints); err != nil {
						return err
					}
				}
			}
		}

		if i >= len(statements) {
			continue
		}
		constraints := statements[i].Claims.Constraints
		if constraints == nil {
			continue
		}
		if constraints.MaxPathLength != nil {
			required := len(entities) - i - 2
			if required < 0 {
				required = 0
			}
			if *constraints.MaxPathLength < required {
				return fmt.Errorf("%w: subordinate statement %q -> %q allows %d intermediates but path has %d",
					ErrMaxPathLength, statements[i].Claims.Issuer, statements[i].Claims.Subject, *constraints.MaxPathLength, required)
			}
		}
		if constraints.NamingConstraints != nil {
			for j := i + 1; j < len(entities); j++ {
				if err := validateNamingConstraints(entities[j].Claims.Subject, constraints.NamingConstraints); err != nil {
					return err
				}
			}
		}
	}
	return nil
}

func validateNamingConstraints(entityID string, constraints *NamingConstraints) error {
	if constraints == nil || (len(constraints.Permitted) == 0 && len(constraints.Excluded) == 0) {
		return nil
	}
	host, err := entityHostname(entityID)
	if err != nil {
		return fmt.Errorf("%w: entity %q has no DNS hostname: %v", ErrNamingConstraint, entityID, err)
	}

	if len(constraints.Permitted) != 0 {
		matched := false
		for _, permitted := range constraints.Permitted {
			if domainSuffixMatch(host, permitted) {
				matched = true
				break
			}
		}
		if !matched {
			return fmt.Errorf("%w: entity %q is outside permitted namespaces", ErrNamingConstraint, entityID)
		}
	}
	for _, excluded := range constraints.Excluded {
		if domainSuffixMatch(host, excluded) {
			return fmt.Errorf("%w: entity %q is in excluded namespace %q", ErrNamingConstraint, entityID, excluded)
		}
	}
	return nil
}

func entityHostname(entityID string) (string, error) {
	parsed, err := url.Parse(entityID)
	if err != nil {
		return "", err
	}
	host := strings.ToLower(strings.TrimSuffix(parsed.Hostname(), "."))
	if host == "" {
		return "", errors.New("URL has no host")
	}
	return host, nil
}

func domainSuffixMatch(host, suffix string) bool {
	suffix = strings.ToLower(strings.TrimSpace(suffix))
	suffix = strings.TrimPrefix(suffix, ".")
	suffix = strings.TrimSuffix(suffix, ".")
	suffix = strings.TrimPrefix(suffix, "*.")
	if suffix == "" {
		return false
	}
	return host == suffix || strings.HasSuffix(host, "."+suffix)
}

func appendStatement(statements []*ParsedStatement, statement *ParsedStatement) []*ParsedStatement {
	out := make([]*ParsedStatement, len(statements)+1)
	copy(out, statements)
	out[len(statements)] = statement
	return out
}

func reverseStatements(statements []*ParsedStatement) []*ParsedStatement {
	out := make([]*ParsedStatement, len(statements))
	for i, statement := range statements {
		out[len(statements)-1-i] = statement
	}
	return out
}

func cloneJWKS(keys JWKS) JWKS {
	out := JWKS{Keys: make([]JWK, len(keys.Keys))}
	copy(out.Keys, keys.Keys)
	for i := range out.Keys {
		out.Keys[i].Certificates = append([]string(nil), out.Keys[i].Certificates...)
	}
	return out
}
