package dane

import (
	"crypto/x509"
	"errors"
	"fmt"
	"time"
)

// Sentinel errors returned by the verification entry points. Callers should
// use errors.Is to classify failures.
var (
	// ErrNilRecordSet is returned when no TLSA RecordSet is supplied.
	ErrNilRecordSet = errors.New("dane: nil TLSA record set")
	// ErrEmptyChain is returned when the presented certificate chain has no
	// end-entity certificate.
	ErrEmptyChain = errors.New("dane: empty certificate chain")
	// ErrDNSSECNotValidated means the TLSA RRset did not pass DNSSEC
	// validation. DNSSEC is a mandatory prerequisite for DANE.
	ErrDNSSECNotValidated = errors.New("dane: TLSA RRset is not DNSSEC validated; DNSSEC validation is mandatory")
	// ErrNoUsableRecords means the RRset contains no record with assigned
	// field values and a consistent association length.
	ErrNoUsableRecords = errors.New("dane: TLSA RRset contains no usable records")
	// ErrNoAssociationMatch means every usable record failed to match any
	// eligible certificate target under its usage policy.
	ErrNoAssociationMatch = errors.New("dane: no usable TLSA association matched the presented certificate chain")
	// ErrPKIXValidation wraps a failed PKIX path validation required by
	// usages PKIX-TA(0) and PKIX-EE(1) (or by the ordinary PKIX fallback).
	ErrPKIXValidation = errors.New("dane: PKIX certificate path validation failed")
	// ErrDowngradeBlocked marks the anti-downgrade outcome: DNSSEC-secure
	// usable TLSA bindings were present but could not authenticate the
	// chain, so the verifier refused to fall back to ordinary PKIX trust.
	ErrDowngradeBlocked = errors.New("dane: DNSSEC-valid TLSA bindings are present but authentication failed; fallback to ordinary PKIX trust is blocked")
)

// Method identifies the authentication path that produced a Decision.
type Method string

const (
	// MethodPKIXTA is authentication via a PKIX-TA(0) TLSA record plus a
	// valid PKIX path.
	MethodPKIXTA Method = "PKIX-TA"
	// MethodPKIXEE is authentication via a PKIX-EE(1) TLSA record plus a
	// valid PKIX path.
	MethodPKIXEE Method = "PKIX-EE"
	// MethodDANETA is authentication via a DANE-TA(2) TLSA pinned anchor.
	MethodDANETA Method = "DANE-TA"
	// MethodDANEEE is authentication via a DANE-EE(3) leaf binding.
	MethodDANEEE Method = "DANE-EE"
	// MethodPKIX is ordinary PKIX validation used only when no usable
	// DNSSEC-secure TLSA binding exists.
	MethodPKIX Method = "PKIX"
)

// Options controls chain validation.
type Options struct {
	// Roots is the PKIX trust anchor pool used for usages PKIX-TA(0) and
	// PKIX-EE(1) and for the ordinary PKIX path. If nil, the system root
	// certificate pool is used.
	Roots *x509.CertPool
	// CurrentTime is the verification time. Zero means time.Now. Tests can
	// pin it to a fixed instant.
	CurrentTime time.Time
	// ServerName is the TLS reference identity (RFC 6125). When non-empty it
	// is enforced during PKIX path validation for usages 0/1, during the
	// DANE-TA anchor path check, and during the ordinary PKIX path.
	// DANE-EE(3) does not need a name check because the record binds the
	// exact end-entity certificate (RFC 7671 Section 5.1).
	ServerName string
}

func (o Options) withDefaults() Options {
	if o.CurrentTime.IsZero() {
		o.CurrentTime = time.Now()
	}
	return o
}

// MatchedBinding describes the single TLSA record that authenticated the
// chain.
type MatchedBinding struct {
	// Record is the TLSA record that matched.
	Record TLSA
	// Method is the usage-dependent authentication method.
	Method Method
	// ChainIndex is the index of the matched certificate in the presented
	// chain (chain[0] is the leaf). It is -1 when the target was
	// reconstructed from an exact full-certificate association.
	ChainIndex int
	// Target is the certificate whose selector-selected bytes matched.
	Target *x509.Certificate
	// Anchor is the trust anchor used for DANE-TA(2) path building.
	Anchor *x509.Certificate
	// PKIXVerified reports that an accompanying PKIX path check passed
	// (usages 0 and 1).
	PKIXVerified bool
}

// Result is the successful outcome of Verify.
type Result struct {
	Binding    MatchedBinding
	PKIXChains [][]*x509.Certificate
}

// Decision is the handshake-layer policy outcome returned by Authenticate.
type Decision struct {
	// Authenticated is true when the chain is acceptable.
	Authenticated bool
	// Method reports which policy authenticated the chain.
	Method Method
	// DANE is the DANE result when Method is one of the TLSA usage methods.
	DANE *Result
	// PKIXChains are the validated PKIX chains for MethodPKIX or for the
	// PKIX usages.
	PKIXChains [][]*x509.Certificate
	// UsedPKIXFallback is true when ordinary PKIX validation was used because
	// no usable DNSSEC-secure TLSA binding existed. It is never true after
	// a usable TLSA set failed to match.
	UsedPKIXFallback bool
}

type certificateCandidate struct {
	cert  *x509.Certificate
	index int
}

type recordOutcome struct {
	binding *MatchedBinding
	chains  [][]*x509.Certificate
	matched bool
	err     error
}

// Verify evaluates the DNSSEC-annotated TLSA record set against the presented
// certificate chain using the full (Usage, Selector, MatchingType) policy
// matrix.
//
// Verify is the DANE-only evaluator: it enforces the DNSSEC gate, skips
// unusable records, and returns the first fully successful binding. It
// returns ErrNoUsableRecords when the RRset has no usable records,
// ErrNoAssociationMatch when usable records match nothing, and an error
// wrapping ErrPKIXValidation when an association matched but the usage's
// mandatory PKIX/chain check failed.
func Verify(recordSet *RecordSet, chain []*x509.Certificate, options Options) (*Result, error) {
	if recordSet == nil {
		return nil, ErrNilRecordSet
	}
	if !recordSet.DNSSECSecure {
		return nil, fmt.Errorf("%w: owner %q", ErrDNSSECNotValidated, recordSet.Owner)
	}
	if len(chain) == 0 || chain[0] == nil {
		return nil, ErrEmptyChain
	}
	opts := options.withDefaults()

	usable := recordSet.UsableRecords()
	if len(usable) == 0 {
		return nil, fmt.Errorf("%w: owner %q", ErrNoUsableRecords, recordSet.Owner)
	}

	var policyErr error
	for i := range usable {
		outcome := evaluateRecord(usable[i], chain, opts)
		if outcome.binding != nil {
			return &Result{Binding: *outcome.binding, PKIXChains: outcome.chains}, nil
		}
		if outcome.matched && outcome.err != nil && policyErr == nil {
			policyErr = outcome.err
		}
	}
	if policyErr != nil {
		return nil, policyErr
	}
	return nil, fmt.Errorf("%w: owner %q: %d usable TLSA record(s) matched no certificate in the chain",
		ErrNoAssociationMatch, recordSet.Owner, len(usable))
}

// Authenticate is the handshake-layer policy entry point.
//
//   - A nil/empty RecordSet means no TLSA data is available: the chain is
//     validated with ordinary PKIX (Options.Roots or the system pool).
//   - A non-empty RecordSet that is not DNSSEC-secure is rejected closed.
//   - A DNSSEC-secure set with no usable records is treated per RFC 6698
//     Section 4.1 ("zero usable certificate associations") and falls back
//     to ordinary PKIX.
//   - A DNSSEC-secure set with usable records is evaluated strictly. Any
//     failure is returned wrapped with ErrDowngradeBlocked; the caller must
//     abort the handshake and must not retry with ordinary trust anchors.
func Authenticate(recordSet *RecordSet, chain []*x509.Certificate, options Options) (*Decision, error) {
	if len(chain) == 0 || chain[0] == nil {
		return nil, ErrEmptyChain
	}
	opts := options.withDefaults()

	if recordSet == nil || len(recordSet.Records) == 0 {
		chains, err := PKIXVerify(chain, opts)
		if err != nil {
			return nil, err
		}
		return &Decision{
			Authenticated:    true,
			Method:           MethodPKIX,
			PKIXChains:       chains,
			UsedPKIXFallback: true,
		}, nil
	}

	if !recordSet.DNSSECSecure {
		return nil, fmt.Errorf("%w: owner %q", ErrDNSSECNotValidated, recordSet.Owner)
	}

	result, err := Verify(recordSet, chain, opts)
	if err != nil {
		if errors.Is(err, ErrNoUsableRecords) {
			chains, pkixErr := PKIXVerify(chain, opts)
			if pkixErr != nil {
				return nil, pkixErr
			}
			return &Decision{
				Authenticated:    true,
				Method:           MethodPKIX,
				PKIXChains:       chains,
				UsedPKIXFallback: true,
			}, nil
		}
		return nil, errors.Join(ErrDowngradeBlocked, err)
	}

	return &Decision{
		Authenticated: true,
		Method:        result.Binding.Method,
		DANE:          result,
		PKIXChains:    result.PKIXChains,
	}, nil
}

// PKIXVerify performs ordinary PKIX path validation of chain[0] against
// Options.Roots (or the system root pool when nil). The remaining chain
// certificates are supplied as intermediates.
func PKIXVerify(chain []*x509.Certificate, options Options) ([][]*x509.Certificate, error) {
	if len(chain) == 0 || chain[0] == nil {
		return nil, ErrEmptyChain
	}
	return pkixVerifyLeaf(chain[0], chain, options.withDefaults())
}

func pkixVerifyLeaf(leaf *x509.Certificate, chain []*x509.Certificate, opts Options) ([][]*x509.Certificate, error) {
	roots := opts.Roots
	if roots == nil {
		systemRoots, err := x509.SystemCertPool()
		if err != nil || systemRoots == nil {
			roots = x509.NewCertPool()
		} else {
			roots = systemRoots
		}
	}
	intermediates := x509.NewCertPool()
	for _, certificate := range chain[1:] {
		if certificate != nil {
			intermediates.AddCert(certificate)
		}
	}
	verifyOptions := x509.VerifyOptions{
		Roots:         roots,
		Intermediates: intermediates,
		CurrentTime:   opts.CurrentTime,
		DNSName:       opts.ServerName,
	}
	chains, err := leaf.Verify(verifyOptions)
	if err != nil {
		return nil, fmt.Errorf("%w: %v", ErrPKIXValidation, err)
	}
	return chains, nil
}

func evaluateRecord(record TLSA, chain []*x509.Certificate, opts Options) recordOutcome {
	switch record.Usage {
	case UsageDANEEE:
		return evaluateLeafBinding(record, chain, opts, MethodDANEEE, false)
	case UsagePKIXEE:
		return evaluateLeafBinding(record, chain, opts, MethodPKIXEE, true)
	case UsageDANETA:
		return evaluateDANETA(record, chain, opts)
	case UsagePKIXTA:
		return evaluatePKIXTA(record, chain, opts)
	default:
		// Valid() already restricts usages to 0..3; keep this defensive.
		return recordOutcome{}
	}
}

// evaluateLeafBinding handles DANE-EE(3) and PKIX-EE(1), whose association
// target is always the presented end-entity certificate (chain[0]).
func evaluateLeafBinding(record TLSA, chain []*x509.Certificate, opts Options, method Method, requirePKIX bool) recordOutcome {
	leaf := chain[0]
	matched, err := record.matchesCertificate(leaf)
	if err != nil {
		return recordOutcome{err: fmt.Errorf("dane: evaluating %s: %w", record, err)}
	}
	if !matched {
		return recordOutcome{}
	}
	outcome := recordOutcome{matched: true}
	binding := &MatchedBinding{
		Record:     record,
		Method:     method,
		ChainIndex: 0,
		Target:     leaf,
	}
	if requirePKIX {
		chains, verifyErr := pkixVerifyLeaf(leaf, chain, opts)
		if verifyErr != nil {
			outcome.err = fmt.Errorf("dane: %s association matched the end entity but mandatory PKIX validation failed: %w",
				method, verifyErr)
			return outcome
		}
		binding.PKIXVerified = true
		outcome.chains = chains
	}
	outcome.binding = binding
	return outcome
}

// evaluateDANETA handles DANE-TA(2): the association matches a CA in the
// presented chain (or a CA reconstructed from an exact-certificate
// association), and the leaf must build a valid path to that CA treated as
// the trust anchor.
func evaluateDANETA(record TLSA, chain []*x509.Certificate, opts Options) recordOutcome {
	candidates := taCandidates(record, chain)
	var policyErr error
	for _, candidate := range candidates {
		matched, err := record.matchesCertificate(candidate.cert)
		if err != nil {
			return recordOutcome{err: fmt.Errorf("dane: evaluating %s: %w", record, err)}
		}
		if !matched {
			continue
		}
		outcome := recordOutcome{matched: true}
		chains, verifyErr := verifyChainToAnchor(chain, candidate.cert, opts)
		if verifyErr != nil {
			policyErr = fmt.Errorf("dane: DANE-TA association matched %q but the leaf does not chain to the pinned anchor: %w",
				candidate.cert.Subject.String(), verifyErr)
			continue
		}
		outcome.binding = &MatchedBinding{
			Record:     record,
			Method:     MethodDANETA,
			ChainIndex: candidate.index,
			Target:     candidate.cert,
			Anchor:     candidate.cert,
		}
		outcome.chains = chains
		return outcome
	}
	if policyErr != nil {
		return recordOutcome{matched: true, err: policyErr}
	}
	return recordOutcome{}
}

// evaluatePKIXTA handles PKIX-TA(0): normal PKIX validation must succeed,
// and the association must match a CA element of the validated path or the
// presented chain. Scanning every chain element implements the RFC 7671
// guidance to keep matching chain elements even after a locally trusted
// certificate is found.
func evaluatePKIXTA(record TLSA, chain []*x509.Certificate, opts Options) recordOutcome {
	leaf := chain[0]
	chains, verifyErr := pkixVerifyLeaf(leaf, chain, opts)
	candidates := pkixTACandidates(record, chain, chains)

	if verifyErr != nil {
		for _, candidate := range candidates {
			matched, matchErr := record.matchesCertificate(candidate.cert)
			if matchErr != nil {
				return recordOutcome{err: fmt.Errorf("dane: evaluating %s: %w", record, matchErr)}
			}
			if matched {
				return recordOutcome{
					matched: true,
					err: fmt.Errorf("dane: PKIX-TA association matched %q but mandatory PKIX validation failed: %w",
						candidate.cert.Subject.String(), verifyErr),
				}
			}
		}
		return recordOutcome{}
	}

	for _, candidate := range candidates {
		matched, err := record.matchesCertificate(candidate.cert)
		if err != nil {
			return recordOutcome{err: fmt.Errorf("dane: evaluating %s: %w", record, err)}
		}
		if matched {
			return recordOutcome{
				binding: &MatchedBinding{
					Record:       record,
					Method:       MethodPKIXTA,
					ChainIndex:   candidate.index,
					Target:       candidate.cert,
					Anchor:       candidate.cert,
					PKIXVerified: true,
				},
				chains: chains,
			}
		}
	}
	return recordOutcome{}
}

// verifyChainToAnchor validates the presented leaf chain using anchor as the
// sole trust anchor. All other presented certificates are intermediates.
func verifyChainToAnchor(chain []*x509.Certificate, anchor *x509.Certificate, opts Options) ([][]*x509.Certificate, error) {
	anchorPool := x509.NewCertPool()
	anchorPool.AddCert(anchor)
	intermediates := x509.NewCertPool()
	for _, certificate := range chain[1:] {
		if certificate != nil {
			intermediates.AddCert(certificate)
		}
	}
	verifyOptions := x509.VerifyOptions{
		Roots:         anchorPool,
		Intermediates: intermediates,
		CurrentTime:   opts.CurrentTime,
		DNSName:       opts.ServerName,
	}
	chains, err := chain[0].Verify(verifyOptions)
	if err != nil {
		return nil, fmt.Errorf("%w: %v", ErrPKIXValidation, err)
	}
	return chains, nil
}

func taCandidates(record TLSA, chain []*x509.Certificate) []certificateCandidate {
	candidates := make([]certificateCandidate, 0, len(chain)+1)
	seen := make(map[string]struct{}, len(chain)+1)
	add := func(certificate *x509.Certificate, index int) {
		if certificate == nil || !certificate.IsCA {
			return
		}
		key := string(certificate.Raw)
		if _, ok := seen[key]; ok {
			return
		}
		seen[key] = struct{}{}
		candidates = append(candidates, certificateCandidate{cert: certificate, index: index})
	}
	for index, certificate := range chain {
		add(certificate, index)
	}
	if record.MatchingType == MatchingExact && record.Selector == SelectorCertificate {
		if parsed, err := x509.ParseCertificate(record.Association); err == nil {
			add(parsed, -1)
		}
	}
	return candidates
}

func pkixTACandidates(record TLSA, chain []*x509.Certificate, validatedChains [][]*x509.Certificate) []certificateCandidate {
	candidates := make([]certificateCandidate, 0, len(chain)+8)
	seen := make(map[string]struct{}, len(chain)+8)
	add := func(certificate *x509.Certificate, index int) {
		if certificate == nil || !certificate.IsCA {
			return
		}
		key := string(certificate.Raw)
		if _, ok := seen[key]; ok {
			return
		}
		seen[key] = struct{}{}
		candidates = append(candidates, certificateCandidate{cert: certificate, index: index})
	}
	for index, certificate := range chain {
		add(certificate, index)
	}
	for _, validatedChain := range validatedChains {
		for _, certificate := range validatedChain {
			add(certificate, -1)
		}
	}
	if record.MatchingType == MatchingExact && record.Selector == SelectorCertificate {
		if parsed, err := x509.ParseCertificate(record.Association); err == nil {
			add(parsed, -1)
		}
	}
	return candidates
}
