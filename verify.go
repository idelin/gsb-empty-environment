package nsec3

import (
	"errors"
	"fmt"
)

var (
	// ErrProofNotFound indicates that the supplied NSEC3 records do not prove
	// the requested denial-of-existence result.
	ErrProofNotFound = errors.New("nsec3: denial proof not found")

	// ErrPositiveAnswer indicates that the NSEC3 bitmap shows the requested
	// type, CNAME, or a delegation that requires an answer/referral rather
	// than NODATA.
	ErrPositiveAnswer = errors.New("nsec3: not a negative answer")

	// ErrReferral indicates NODATA was claimed at a non-apex delegation.
	ErrReferral = errors.New("nsec3: delegation response is not NODATA")
)

// DenialKind classifies a validated negative or wildcard result.
type DenialKind uint8

const (
	DenialNODATA DenialKind = iota + 1
	DenialNXDOMAIN
	DenialWildcardAnswer
	DenialWildcardNODATA
)

// Aliases with a proof-oriented prefix.
const (
	ProofNODATA         = DenialNODATA
	ProofNXDOMAIN       = DenialNXDOMAIN
	ProofWildcardAnswer = DenialWildcardAnswer
	ProofWildcardNODATA = DenialWildcardNODATA
)

func (k DenialKind) String() string {
	switch k {
	case DenialNODATA:
		return "NODATA"
	case DenialNXDOMAIN:
		return "NXDOMAIN"
	case DenialWildcardAnswer:
		return "wildcard answer"
	case DenialWildcardNODATA:
		return "wildcard NODATA"
	default:
		return "unknown"
	}
}

// VerifierOptions supplies deployment context that cannot be inferred from
// NSEC3 records alone.
type VerifierOptions struct {
	MaxIterations       uint16
	UnsignedDelegations []string
}

// Verifier validates RFC 5155 denial-of-existence proofs. Records may be a
// complete chain or the minimal set of NSEC3 RRs from a response.
type Verifier struct {
	Apex                string
	Params              NSEC3Params
	Records             []NSEC3Record
	UnsignedDelegations []string

	apex     domainName
	exact    map[string]int
	unsigned map[string]bool
	maxIter  uint16
}

// NewVerifier validates and indexes a set of NSEC3 records.
func NewVerifier(apex string, params NSEC3Params, records []NSEC3Record, options ...VerifierOptions) (*Verifier, error) {
	apexName, err := parseName(apex)
	if err != nil {
		return nil, err
	}
	cfg := VerifierOptions{}
	if len(options) > 0 {
		cfg = options[0]
	}
	if cfg.MaxIterations == 0 {
		cfg.MaxIterations = DefaultMaxIterations
	}
	if err := params.validate(cfg.MaxIterations); err != nil {
		return nil, err
	}

	v := &Verifier{
		Apex:     apexName.String(),
		Params:   NSEC3Params{Salt: append([]byte(nil), params.Salt...), Iterations: params.Iterations},
		Records:  make([]NSEC3Record, len(records)),
		apex:     apexName,
		exact:    make(map[string]int, len(records)),
		unsigned: make(map[string]bool),
		maxIter:  cfg.MaxIterations,
	}
	for i := range records {
		record := records[i].Clone()
		if record.OwnerHash == nil {
			return nil, fmt.Errorf("%w: record %d has no owner hash", ErrInvalidNSEC3, i)
		}
		if err := record.Validate(&params, cfg.MaxIterations); err != nil {
			return nil, fmt.Errorf("nsec3: record %d: %w", i, err)
		}
		key := string(record.OwnerHash)
		if previous, exists := v.exact[key]; exists {
			return nil, fmt.Errorf("%w: duplicate owner hash at records %d and %d", ErrInvalidNSEC3, previous, i)
		}
		v.exact[key] = i
		v.Records[i] = record
	}

	for _, name := range cfg.UnsignedDelegations {
		n, err := parseName(name)
		if err != nil {
			return nil, err
		}
		if !n.isSubdomainOf(apexName) {
			return nil, fmt.Errorf("nsec3: unsigned delegation %q is outside zone %q", name, apexName.String())
		}
		v.UnsignedDelegations = append(v.UnsignedDelegations, n.String())
		v.unsigned[n.key()] = true
	}
	return v, nil
}

// NewVerifierFromZone creates a verifier using a built zone's records and
// Opt-Out delegation metadata.
func NewVerifierFromZone(zone *Zone) (*Verifier, error) {
	if zone == nil {
		return nil, fmt.Errorf("nsec3: nil zone")
	}
	return zone.NewVerifier()
}

// ExactMatch returns the NSEC3 record whose owner hash equals hash.
func (v *Verifier) ExactMatch(hash []byte) *NSEC3Record {
	i, ok := v.exact[string(hash)]
	if !ok {
		return nil
	}
	return &v.Records[i]
}

// Covering returns an NSEC3 record whose hash interval strictly covers hash.
func (v *Verifier) Covering(hash []byte) *NSEC3Record {
	if v.ExactMatch(hash) != nil {
		return nil
	}
	for i := range v.Records {
		if CoversHash(v.Records[i], hash) {
			return &v.Records[i]
		}
	}
	return nil
}

// CoveringHash is an alias for Covering.
func (v *Verifier) CoveringHash(hash []byte) *NSEC3Record { return v.Covering(hash) }

func (v *Verifier) hashName(name domainName) ([]byte, error) {
	return HashNameWithLimit(name.String(), v.Params.Salt, v.Params.Iterations, v.maxIter)
}

func (v *Verifier) closestEncloser(qname domainName) (domainName, *NSEC3Record, error) {
	if !qname.isSubdomainOf(v.apex) {
		return domainName{}, nil, fmt.Errorf("%w: %q is outside zone %q", ErrInvalidName, qname.String(), v.Apex)
	}
	current := qname
	for {
		hash, err := v.hashName(current)
		if err != nil {
			return domainName{}, nil, err
		}
		if record := v.ExactMatch(hash); record != nil {
			return current, record, nil
		}
		if current.equal(v.apex) {
			break
		}
		parent, ok := current.parent()
		if !ok || !parent.isSubdomainOf(v.apex) {
			break
		}
		current = parent
	}
	return domainName{}, nil, fmt.Errorf("%w: no matching closest encloser NSEC3", ErrProofNotFound)
}

// FindClosestEncloser returns the longest existing ancestor of qname proven by
// an exact NSEC3 match.
func (v *Verifier) FindClosestEncloser(qname string) (string, *NSEC3Record, error) {
	name, err := parseName(qname)
	if err != nil {
		return "", nil, err
	}
	ce, record, err := v.closestEncloser(name)
	if err != nil {
		return "", nil, err
	}
	return ce.String(), record, nil
}

func (v *Verifier) underUnsignedDelegation(name domainName) bool {
	current := name
	for current.isSubdomainOf(v.apex) {
		if v.unsigned[current.key()] {
			return true
		}
		if current.equal(v.apex) {
			break
		}
		parent, ok := current.parent()
		if !ok {
			break
		}
		current = parent
	}
	return false
}

// NXDOMAINProof contains the three RFC 5155 §8.4 evidence records.
type NXDOMAINProof struct {
	QName                 string
	ClosestEncloser       string
	NextCloser            string
	Wildcard              string
	ClosestEncloserRecord *NSEC3Record
	NextCloserCover       *NSEC3Record
	WildcardCover         *NSEC3Record
}

// VerifyNXDOMAIN verifies a closest-encloser, next-closer-cover, and
// wildcard-cover proof. A wildcard that exists, an exact QNAME match, or a
// known unsigned delegation makes an NXDOMAIN claim invalid.
func (v *Verifier) VerifyNXDOMAIN(qname string) (*NXDOMAINProof, error) {
	q, err := parseName(qname)
	if err != nil {
		return nil, err
	}
	if !q.isSubdomainOf(v.apex) {
		return nil, fmt.Errorf("%w: %q is outside zone %q", ErrInvalidName, q.String(), v.Apex)
	}
	if v.underUnsignedDelegation(q) {
		return nil, fmt.Errorf("%w: %q is an Opt-Out unsigned delegation", ErrProofNotFound, q.String())
	}
	qhash, err := v.hashName(q)
	if err != nil {
		return nil, err
	}
	if v.ExactMatch(qhash) != nil {
		return nil, fmt.Errorf("%w: QNAME exists", ErrProofNotFound)
	}

	ce, ceRecord, err := v.closestEncloser(q)
	if err != nil {
		return nil, err
	}
	if ce.equal(q) {
		return nil, fmt.Errorf("%w: QNAME is the closest encloser", ErrProofNotFound)
	}
	nc, err := nextCloser(q, ce)
	if err != nil {
		return nil, err
	}
	nchash, err := v.hashName(nc)
	if err != nil {
		return nil, err
	}
	if v.ExactMatch(nchash) != nil {
		return nil, fmt.Errorf("%w: next closer name exists", ErrProofNotFound)
	}
	ncCover := v.Covering(nchash)
	if ncCover == nil {
		return nil, fmt.Errorf("%w: next closer name is not covered", ErrProofNotFound)
	}

	wildcard, err := ce.wildcard()
	if err != nil {
		return nil, err
	}
	wildcardHash, err := v.hashName(wildcard)
	if err != nil {
		return nil, err
	}
	if v.ExactMatch(wildcardHash) != nil {
		return nil, fmt.Errorf("%w: wildcard %q exists", ErrProofNotFound, wildcard.String())
	}
	wildcardCover := v.Covering(wildcardHash)
	if wildcardCover == nil {
		return nil, fmt.Errorf("%w: wildcard is not covered", ErrProofNotFound)
	}

	return &NXDOMAINProof{
		QName:                 q.String(),
		ClosestEncloser:       ce.String(),
		NextCloser:            nc.String(),
		Wildcard:              wildcard.String(),
		ClosestEncloserRecord: ceRecord,
		NextCloserCover:       ncCover,
		WildcardCover:         wildcardCover,
	}, nil
}

// NODATAOptions supplies caller-known query context.
type NODATAOptions struct {
	// UnsignedDelegation asserts that QNAME is an unsigned delegation in an
	// Opt-Out zone. It enables validation of a covering Opt-Out NSEC3.
	UnsignedDelegation bool
}

// NODATAProof contains either an exact-match NSEC3 (Record) or an Opt-Out
// covering NSEC3 (Cover).
type NODATAProof struct {
	QName     string
	QueryType uint16
	Record    *NSEC3Record
	OptOut    bool
	Cover     *NSEC3Record
}

// VerifyNODATA validates an exact-match NODATA proof or an Opt-Out proof for
// an unsigned delegation. QTYPE=DS is treated as a delegation query for the
// Opt-Out case, because the delegation/DS ambiguity is inherent to Opt-Out.
func (v *Verifier) VerifyNODATA(qname string, qtype uint16, options ...NODATAOptions) (*NODATAProof, error) {
	q, err := parseName(qname)
	if err != nil {
		return nil, err
	}
	if !q.isSubdomainOf(v.apex) {
		return nil, fmt.Errorf("%w: %q is outside zone %q", ErrInvalidName, q.String(), v.Apex)
	}
	qhash, err := v.hashName(q)
	if err != nil {
		return nil, err
	}

	if record := v.ExactMatch(qhash); record != nil {
		if record.Types.Has(qtype) || (qtype == TypeANY && len(record.Types) != 0) {
			return nil, fmt.Errorf("%w: type %s exists", ErrPositiveAnswer, TypeName(qtype))
		}
		if record.Types.Has(TypeCNAME) {
			return nil, fmt.Errorf("%w: CNAME exists", ErrPositiveAnswer)
		}
		if record.Types.Has(TypeNS) && !q.equal(v.apex) && qtype != TypeDS {
			return nil, fmt.Errorf("%w: non-apex NS at %q", ErrReferral, q.String())
		}
		return &NODATAProof{QName: q.String(), QueryType: qtype, Record: record}, nil
	}

	cfg := NODATAOptions{}
	if len(options) > 0 {
		cfg = options[0]
	}
	allowOptOut := cfg.UnsignedDelegation || v.unsigned[q.key()] || qtype == TypeDS
	if allowOptOut {
		if cover := v.Covering(qhash); cover != nil && cover.OptOut() {
			return &NODATAProof{
				QName:     q.String(),
				QueryType: qtype,
				OptOut:    true,
				Cover:     cover,
			}, nil
		}
	}
	return nil, fmt.Errorf("%w: no exact NSEC3 or Opt-Out covering proof for NODATA", ErrProofNotFound)
}

// VerifyOptOutNODATA validates only the Opt-Out covering form of NODATA. The
// caller is responsible for knowing that QNAME is an unsigned delegation.
func (v *Verifier) VerifyOptOutNODATA(qname string, qtype uint16) (*NODATAProof, error) {
	q, err := parseName(qname)
	if err != nil {
		return nil, err
	}
	if !q.isSubdomainOf(v.apex) {
		return nil, fmt.Errorf("%w: %q is outside zone %q", ErrInvalidName, q.String(), v.Apex)
	}
	qhash, err := v.hashName(q)
	if err != nil {
		return nil, err
	}
	if v.ExactMatch(qhash) != nil {
		return nil, fmt.Errorf("%w: QNAME has an exact NSEC3", ErrProofNotFound)
	}
	cover := v.Covering(qhash)
	if cover == nil || !cover.OptOut() {
		return nil, fmt.Errorf("%w: QNAME is not covered by an Opt-Out NSEC3", ErrProofNotFound)
	}
	return &NODATAProof{
		QName:     q.String(),
		QueryType: qtype,
		OptOut:    true,
		Cover:     cover,
	}, nil
}

// WildcardProof contains the next-closer nonexistence evidence used for
// wildcard synthesis. WildcardRecord is present when the wildcard owner's
// NSEC3 record was supplied.
type WildcardProof struct {
	QName                 string
	QueryType             uint16
	ClosestEncloser       string
	NextCloser            string
	Wildcard              string
	ClosestEncloserRecord *NSEC3Record
	NextCloserCover       *NSEC3Record
	WildcardRecord        *NSEC3Record
}

func wildcardHasAnswer(types TypeBitmap, qtype uint16) bool {
	if qtype == TypeANY {
		return len(types) != 0
	}
	return types.Has(qtype) || types.Has(TypeCNAME)
}

func (v *Verifier) wildcardProof(qname string, qtype uint16, mode DenialKind, requireWildcardRecord bool) (*WildcardProof, error) {
	q, err := parseName(qname)
	if err != nil {
		return nil, err
	}
	if !q.isSubdomainOf(v.apex) {
		return nil, fmt.Errorf("%w: %q is outside zone %q", ErrInvalidName, q.String(), v.Apex)
	}
	qhash, err := v.hashName(q)
	if err != nil {
		return nil, err
	}
	if v.ExactMatch(qhash) != nil {
		return nil, fmt.Errorf("%w: QNAME exists and cannot be a wildcard expansion", ErrProofNotFound)
	}
	ce, ceRecord, err := v.closestEncloser(q)
	if err != nil {
		return nil, err
	}
	if ce.equal(q) {
		return nil, fmt.Errorf("%w: QNAME is the closest encloser", ErrProofNotFound)
	}
	nc, err := nextCloser(q, ce)
	if err != nil {
		return nil, err
	}
	nchash, err := v.hashName(nc)
	if err != nil {
		return nil, err
	}
	if v.ExactMatch(nchash) != nil {
		return nil, fmt.Errorf("%w: next closer name exists", ErrProofNotFound)
	}
	ncCover := v.Covering(nchash)
	if ncCover == nil {
		return nil, fmt.Errorf("%w: next closer name is not covered", ErrProofNotFound)
	}
	wildcard, err := ce.wildcard()
	if err != nil {
		return nil, err
	}
	wildcardHash, err := v.hashName(wildcard)
	if err != nil {
		return nil, err
	}
	wildcardRecord := v.ExactMatch(wildcardHash)

	switch mode {
	case DenialWildcardAnswer:
		if wildcardRecord == nil && requireWildcardRecord {
			return nil, fmt.Errorf("%w: no exact NSEC3 for wildcard %q", ErrProofNotFound, wildcard.String())
		}
		if wildcardRecord != nil && !wildcardHasAnswer(wildcardRecord.Types, qtype) {
			return nil, fmt.Errorf("%w: wildcard has neither %s nor CNAME", ErrProofNotFound, TypeName(qtype))
		}
	case DenialWildcardNODATA:
		if wildcardRecord == nil {
			return nil, fmt.Errorf("%w: no exact NSEC3 for wildcard %q", ErrProofNotFound, wildcard.String())
		}
		if wildcardHasAnswer(wildcardRecord.Types, qtype) {
			return nil, fmt.Errorf("%w: wildcard has an answer for %s", ErrPositiveAnswer, TypeName(qtype))
		}
	case 0:
		// Expansion-only proof: caller authenticates the wildcard RRset via
		// its RRSIG.
	default:
		return nil, fmt.Errorf("nsec3: invalid wildcard proof mode")
	}

	return &WildcardProof{
		QName:                 q.String(),
		QueryType:             qtype,
		ClosestEncloser:       ce.String(),
		NextCloser:            nc.String(),
		Wildcard:              wildcard.String(),
		ClosestEncloserRecord: ceRecord,
		NextCloserCover:       ncCover,
		WildcardRecord:        wildcardRecord,
	}, nil
}

// VerifyWildcardAnswer validates a wildcard-expanded positive answer by
// proving that the next closer name does not exist. If the wildcard owner's
// exact NSEC3 RR is also supplied, its bitmap must contain QTYPE or CNAME.
// Otherwise, the caller must authenticate the wildcard RRset via its RRSIG,
// as required by RFC 5155 §8.7.
func (v *Verifier) VerifyWildcardAnswer(qname string, qtype uint16) (*WildcardProof, error) {
	return v.wildcardProof(qname, qtype, DenialWildcardAnswer, false)
}

// VerifyWildcardNODATA validates a wildcard-expanded NODATA answer.
func (v *Verifier) VerifyWildcardNODATA(qname string, qtype uint16) (*WildcardProof, error) {
	return v.wildcardProof(qname, qtype, DenialWildcardNODATA, true)
}

// VerifyWildcardExpansion verifies only that the next closer name is proven
// absent and that the closest encloser exists. It is intended for validators
// that authenticate the wildcard RRset separately through its RRSIG.
func (v *Verifier) VerifyWildcardExpansion(qname string) (*WildcardProof, error) {
	return v.wildcardProof(qname, 0, 0, false)
}

// DenialProof is the classified result of VerifyDenial.
type DenialProof struct {
	Kind     DenialKind
	NODATA   *NODATAProof
	NXDOMAIN *NXDOMAINProof
	Wildcard *WildcardProof
}

// VerifyDenial attempts exact NODATA, Opt-Out NODATA, wildcard answer,
// wildcard NODATA, and NXDOMAIN in protocol-appropriate order.
func (v *Verifier) VerifyDenial(qname string, qtype uint16, options ...NODATAOptions) (*DenialProof, error) {
	q, err := parseName(qname)
	if err != nil {
		return nil, err
	}
	if !q.isSubdomainOf(v.apex) {
		return nil, fmt.Errorf("%w: %q is outside zone %q", ErrInvalidName, q.String(), v.Apex)
	}
	qhash, err := v.hashName(q)
	if err != nil {
		return nil, err
	}

	if v.ExactMatch(qhash) != nil {
		nodata, err := v.VerifyNODATA(qname, qtype, options...)
		if err != nil {
			return nil, err
		}
		return &DenialProof{Kind: DenialNODATA, NODATA: nodata}, nil
	}

	if nodata, err := v.VerifyNODATA(qname, qtype, options...); err == nil {
		return &DenialProof{Kind: DenialNODATA, NODATA: nodata}, nil
	}
	if wildcard, err := v.wildcardProof(qname, qtype, DenialWildcardAnswer, true); err == nil {
		return &DenialProof{Kind: DenialWildcardAnswer, Wildcard: wildcard}, nil
	}
	if wildcard, err := v.VerifyWildcardNODATA(qname, qtype); err == nil {
		return &DenialProof{Kind: DenialWildcardNODATA, Wildcard: wildcard}, nil
	}
	if proof, err := v.VerifyNXDOMAIN(qname); err == nil {
		return &DenialProof{Kind: DenialNXDOMAIN, NXDOMAIN: proof}, nil
	} else {
		return nil, err
	}
}
