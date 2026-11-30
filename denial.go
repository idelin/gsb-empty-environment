package dnssec

import (
	"bytes"
	"fmt"
)

// DenialKind selects the RFC 5155 authenticated-denial proof being checked.
type DenialKind int

const (
	DenialNXDOMAIN DenialKind = iota
	DenialNODATA
	DenialUnsignedDelegation
	DenialWildcardExpansion
)

// String returns a stable name for the proof kind.
func (k DenialKind) String() string {
	switch k {
	case DenialNXDOMAIN:
		return "NXDOMAIN"
	case DenialNODATA:
		return "NODATA"
	case DenialUnsignedDelegation:
		return "UnsignedDelegation"
	case DenialWildcardExpansion:
		return "WildcardExpansion"
	default:
		return "Unknown"
	}
}

// DenialRequest describes the denial proof a resolver needs to verify.
type DenialRequest struct {
	QueryName string
	QueryType uint16
	Kind      DenialKind
}

// ClosestEncloserProof identifies the closest provable encloser of a query
// name and the related next-closer and wildcard names.  Exact is true when
// the query name itself has an exact NSEC3 match.
type ClosestEncloserProof struct {
	QueryName       string
	ClosestEncloser string
	NextCloser      string
	Wildcard        string
	Exact           bool

	ClosestEncloserRecord *NSEC3Record
	NextCloserHash        []byte
	WildcardHash          []byte
}

// DenialResult records the NSEC3 records that made a validation successful.
type DenialResult struct {
	Kind      DenialKind
	QueryName string
	QueryType uint16

	ClosestEncloser string
	NextCloser      string
	Wildcard        string

	ClosestEncloserProof *NSEC3Record
	NextCloserProof      *NSEC3Record
	WildcardProof        *NSEC3Record
	ExactProof           *NSEC3Record

	OptOut           bool
	EmptyNonTerminal bool
}

// Validator controls NSEC3 policy.  The zero value is usable and applies
// DefaultMaxNSEC3Iterations.
type Validator struct {
	MaxIterations uint16
}

// NewValidator creates a Validator with an optional iteration limit.
func NewValidator(maxIterations ...uint16) *Validator {
	v := &Validator{}
	if len(maxIterations) != 0 {
		v.MaxIterations = maxIterations[0]
	}
	return v
}

func (v *Validator) maxIterations() uint16 {
	if v == nil || v.MaxIterations == 0 {
		return DefaultMaxNSEC3Iterations
	}
	return v.MaxIterations
}

func (v *Validator) makeSet(records []NSEC3Record) (*NSEC3Set, error) {
	return NewNSEC3Set(records, v.maxIterations())
}

// ValidateDenial dispatches to the proof validator selected by req.Kind.
func (v *Validator) ValidateDenial(req DenialRequest, records []NSEC3Record) (*DenialResult, error) {
	switch req.Kind {
	case DenialNXDOMAIN:
		return v.ValidateNXDOMAIN(req.QueryName, records)
	case DenialNODATA:
		return v.ValidateNODATA(req.QueryName, req.QueryType, records)
	case DenialUnsignedDelegation:
		return v.ValidateUnsignedDelegation(req.QueryName, records)
	case DenialWildcardExpansion:
		return v.ValidateWildcardExpansion(req.QueryName, req.QueryType, records)
	default:
		return nil, fmt.Errorf("%w: %d", ErrInvalidDenialKind, req.Kind)
	}
}

// ValidateNXDOMAIN verifies the three-part RFC 5155 NXDOMAIN proof:
// closest encloser exists, the next closer name is covered, and the wildcard
// at the closest encloser is covered.  Opt-Out records cannot make an
// ordinary NXDOMAIN proof, because the covered span might contain an
// unsigned delegation.
func (v *Validator) ValidateNXDOMAIN(qname string, records []NSEC3Record) (*DenialResult, error) {
	set, err := v.makeSet(records)
	if err != nil {
		return nil, err
	}
	closest, err := set.ProveClosestEncloser(qname)
	if err != nil {
		return nil, err
	}
	if closest.Exact {
		return nil, fmt.Errorf("%w: %s", ErrExactNameExists, qname)
	}
	nextRecord, err := findCover(set.Records, closest.NextCloserHash, coverNoOptOut)
	if err != nil {
		return nil, fmt.Errorf("next closer %s: %w", closest.NextCloser, err)
	}
	if nextRecord == nil {
		return nil, fmt.Errorf("%w: %s", ErrNextCloserNotCovered, closest.NextCloser)
	}
	wildcardRecord, err := findCover(set.Records, closest.WildcardHash, coverNoOptOut)
	if err != nil {
		return nil, fmt.Errorf("wildcard %s: %w", closest.Wildcard, err)
	}
	if wildcardRecord == nil {
		return nil, fmt.Errorf("%w: %s", ErrWildcardNotCovered, closest.Wildcard)
	}

	return &DenialResult{
		Kind:                 DenialNXDOMAIN,
		QueryName:            closest.QueryName,
		ClosestEncloser:      closest.ClosestEncloser,
		NextCloser:           closest.NextCloser,
		Wildcard:             closest.Wildcard,
		ClosestEncloserProof: closest.ClosestEncloserRecord,
		NextCloserProof:      nextRecord,
		WildcardProof:        wildcardRecord,
	}, nil
}

// ValidateNODATA proves that an existing name has no RRset of qtype.  A
// matching NSEC3 record must omit both qtype and CNAME.  A matching record
// with an empty Type Bit Maps field proves an empty non-terminal.
func (v *Validator) ValidateNODATA(qname string, qtype uint16, records []NSEC3Record) (*DenialResult, error) {
	set, err := v.makeSet(records)
	if err != nil {
		return nil, err
	}
	name, err := ParseName(qname)
	if err != nil {
		return nil, err
	}
	hash, err := set.HashName(name.String())
	if err != nil {
		return nil, err
	}
	exact := findExact(set.Records, hash)
	if exact == nil {
		return nil, fmt.Errorf("%w: %s", ErrNoExactNSEC3, qname)
	}
	if exact.HasType(qtype) || exact.HasType(TypeCNAME) {
		return nil, fmt.Errorf("%w: %s type %d", ErrTypeNotDenied, qname, qtype)
	}

	wildcard, _ := name.Prepend("*")
	return &DenialResult{
		Kind:             DenialNODATA,
		QueryName:        name.String(),
		QueryType:        qtype,
		ClosestEncloser:  name.String(),
		Wildcard:         wildcard.String(),
		ExactProof:       exact,
		EmptyNonTerminal: len(exact.Types) == 0,
	}, nil
}

// ValidateUnsignedDelegation verifies an Opt-Out proof.  The record covering
// the next closer name must have the Opt-Out flag set.  This is the only
// proof kind for which that flag is accepted.
func (v *Validator) ValidateUnsignedDelegation(qname string, records []NSEC3Record) (*DenialResult, error) {
	set, err := v.makeSet(records)
	if err != nil {
		return nil, err
	}
	closest, err := set.ProveClosestEncloser(qname)
	if err != nil {
		return nil, err
	}
	if closest.Exact {
		return nil, fmt.Errorf("%w: %s", ErrExactNameExists, qname)
	}

	nextRecord, err := findCover(set.Records, closest.NextCloserHash, coverOptOut)
	if err != nil {
		return nil, fmt.Errorf("next closer %s: %w", closest.NextCloser, err)
	}
	if nextRecord == nil {
		return nil, fmt.Errorf("%w: %s", ErrNextCloserNotCovered, closest.NextCloser)
	}

	return &DenialResult{
		Kind:                 DenialUnsignedDelegation,
		QueryName:            closest.QueryName,
		ClosestEncloser:      closest.ClosestEncloser,
		NextCloser:           closest.NextCloser,
		Wildcard:             closest.Wildcard,
		ClosestEncloserProof: closest.ClosestEncloserRecord,
		NextCloserProof:      nextRecord,
		OptOut:               true,
	}, nil
}

// ValidateWildcardExpansion verifies that the direct query name does not
// exist, that it is covered by a non-Opt-Out interval, and that an exact
// NSEC3 record proves the wildcard at the closest encloser.  If qtype is not
// zero, the wildcard's Type Bit Maps must contain qtype or CNAME.
func (v *Validator) ValidateWildcardExpansion(qname string, qtype uint16, records []NSEC3Record) (*DenialResult, error) {
	set, err := v.makeSet(records)
	if err != nil {
		return nil, err
	}
	closest, err := set.ProveClosestEncloser(qname)
	if err != nil {
		return nil, err
	}
	if closest.Exact {
		return nil, fmt.Errorf("%w: %s", ErrExactNameExists, qname)
	}
	nextRecord, err := findCover(set.Records, closest.NextCloserHash, coverNoOptOut)
	if err != nil {
		return nil, fmt.Errorf("next closer %s: %w", closest.NextCloser, err)
	}
	if nextRecord == nil {
		return nil, fmt.Errorf("%w: %s", ErrNextCloserNotCovered, closest.NextCloser)
	}

	wildcardRecord := findExact(set.Records, closest.WildcardHash)
	if wildcardRecord == nil {
		return nil, fmt.Errorf("%w: %s", ErrWildcardNotMatched, closest.Wildcard)
	}
	if wildcardRecord.OptOut {
		return nil, fmt.Errorf("%w: wildcard %s", ErrOptOutForbidden, closest.Wildcard)
	}
	if qtype != 0 && !wildcardRecord.HasType(qtype) && !wildcardRecord.HasType(TypeCNAME) {
		return nil, fmt.Errorf("%w: wildcard %s type %d", ErrTypeNotDenied, closest.Wildcard, qtype)
	}

	return &DenialResult{
		Kind:                 DenialWildcardExpansion,
		QueryName:            closest.QueryName,
		QueryType:            qtype,
		ClosestEncloser:      closest.ClosestEncloser,
		NextCloser:           closest.NextCloser,
		Wildcard:             closest.Wildcard,
		ClosestEncloserProof: closest.ClosestEncloserRecord,
		NextCloserProof:      nextRecord,
		WildcardProof:        wildcardRecord,
	}, nil
}

// ProveClosestEncloser starts at qname and walks toward the root until an
// exact NSEC3 owner hash is found.  The first match is the closest encloser.
func (s *NSEC3Set) ProveClosestEncloser(qname string) (*ClosestEncloserProof, error) {
	if s == nil {
		return nil, fmt.Errorf("%w: nil set", ErrInvalidNSEC3)
	}
	query, err := ParseName(qname)
	if err != nil {
		return nil, err
	}

	for drop := 0; drop <= query.NumLabels(); drop++ {
		candidate, err := query.Suffix(drop)
		if err != nil {
			return nil, err
		}
		candidateHash, err := s.HashName(candidate.String())
		if err != nil {
			return nil, err
		}
		record := findExact(s.Records, candidateHash)
		if record == nil {
			continue
		}

		wildcard, err := candidate.Prepend("*")
		if err != nil {
			return nil, err
		}
		wildcardHash, err := s.HashName(wildcard.String())
		if err != nil {
			return nil, err
		}
		proof := &ClosestEncloserProof{
			QueryName:             query.String(),
			ClosestEncloser:       candidate.String(),
			Wildcard:              wildcard.String(),
			Exact:                 drop == 0,
			ClosestEncloserRecord: record,
			WildcardHash:          wildcardHash,
		}
		if drop > 0 {
			nextCloser, err := query.Suffix(drop - 1)
			if err != nil {
				return nil, err
			}
			nextHash, err := s.HashName(nextCloser.String())
			if err != nil {
				return nil, err
			}
			proof.NextCloser = nextCloser.String()
			proof.NextCloserHash = nextHash
		}
		return proof, nil
	}
	return nil, fmt.Errorf("%w for %s", ErrNoClosestEncloser, qname)
}

// FindClosestEncloser is a package-level convenience wrapper.
func FindClosestEncloser(qname string, records []NSEC3Record, maxIterations uint16) (*ClosestEncloserProof, error) {
	set, err := NewNSEC3Set(records, maxIterations)
	if err != nil {
		return nil, err
	}
	return set.ProveClosestEncloser(qname)
}

type optOutPolicy int

const (
	coverAny optOutPolicy = iota
	coverNoOptOut
	coverOptOut
)

func findExact(records []NSEC3Record, hash []byte) *NSEC3Record {
	for i := range records {
		if bytes.Equal(records[i].OwnerHash, hash) {
			return &records[i]
		}
	}
	return nil
}

func findCover(records []NSEC3Record, hash []byte, policy optOutPolicy) (*NSEC3Record, error) {
	covers := false
	for i := range records {
		record := &records[i]
		if !record.CoversHash(hash) {
			continue
		}
		covers = true
		switch policy {
		case coverAny:
			return record, nil
		case coverNoOptOut:
			if !record.OptOut {
				return record, nil
			}
		case coverOptOut:
			if record.OptOut {
				return record, nil
			}
		}
	}
	if !covers {
		return nil, nil
	}
	if policy == coverOptOut {
		return nil, ErrOptOutRequired
	}
	return nil, ErrOptOutForbidden
}

// ValidateDenial is a package-level wrapper using default policy.
func ValidateDenial(req DenialRequest, records []NSEC3Record) (*DenialResult, error) {
	return (*Validator)(nil).ValidateDenial(req, records)
}

// ValidateNXDOMAIN is a package-level wrapper using default policy.
func ValidateNXDOMAIN(qname string, records []NSEC3Record) (*DenialResult, error) {
	return (*Validator)(nil).ValidateNXDOMAIN(qname, records)
}

// ValidateNODATA is a package-level wrapper using default policy.
func ValidateNODATA(qname string, qtype uint16, records []NSEC3Record) (*DenialResult, error) {
	return (*Validator)(nil).ValidateNODATA(qname, qtype, records)
}

// ValidateUnsignedDelegation is a package-level wrapper using default policy.
func ValidateUnsignedDelegation(qname string, records []NSEC3Record) (*DenialResult, error) {
	return (*Validator)(nil).ValidateUnsignedDelegation(qname, records)
}

// ValidateWildcardExpansion is a package-level wrapper using default policy.
func ValidateWildcardExpansion(qname string, qtype uint16, records []NSEC3Record) (*DenialResult, error) {
	return (*Validator)(nil).ValidateWildcardExpansion(qname, qtype, records)
}
