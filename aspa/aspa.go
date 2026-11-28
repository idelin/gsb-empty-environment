// Package aspa implements Autonomous System Provider Authorization (ASPA)
// provider tables and valley-free AS_PATH verification.
//
// AS_PATH values passed to this package are in normal BGP wire order: the
// first element is the neighbor from which the route was received and the last
// element is the origin AS.  Consecutive duplicate ASNs (AS-Prepending) are
// collapsed before verification.  AS_SET segments are rejected as Invalid.
package aspa

import (
	"errors"
	"fmt"
	"sort"
	"sync"
)

// ASN is a 32-bit autonomous system number.
type ASN = uint32

// Result is the three-valued outcome of ASPA path verification.
type Result uint8

const (
	// Unknown means that at least one required hop has no ASPA attestation, but
	// no available attestation proves the path invalid.
	Unknown Result = iota
	// Valid means the path is authorized by the available ASPA data.
	Valid
	// Invalid means the path has an explicit provider-relationship violation,
	// an AS_SET, an AS loop, or an unexplained valley.
	Invalid
)

func (r Result) String() string {
	switch r {
	case Valid:
		return "Valid"
	case Invalid:
		return "Invalid"
	case Unknown:
		return "Unknown"
	default:
		return fmt.Sprintf("Result(%d)", uint8(r))
	}
}

// Relation is the relationship of the BGP neighbor to the local AS.
type Relation uint8

const (
	// RelationCustomer means the route was received from a customer.
	RelationCustomer Relation = iota
	// RelationPeer means the route was received from a lateral peer.
	RelationPeer
	// RelationProvider means the route was received from a provider.
	RelationProvider
)

// Common aliases for the neighbor relationship.
const (
	FromCustomer = RelationCustomer
	FromPeer     = RelationPeer
	FromProvider = RelationProvider
)

func (r Relation) String() string {
	switch r {
	case RelationCustomer:
		return "Customer"
	case RelationPeer:
		return "Peer"
	case RelationProvider:
		return "Provider"
	default:
		return fmt.Sprintf("Relation(%d)", uint8(r))
	}
}

// Authorization is the result of the ASPA provider-authorization function
// authorized(customer, provider).
type Authorization uint8

const (
	// AuthNoAttestation means that no ASPA record exists for the customer.
	AuthNoAttestation Authorization = iota
	// AuthNotProvider means that the customer has an ASPA record that does not
	// list the provider.
	AuthNotProvider
	// AuthProvider means that the customer's ASPA record lists the provider.
	AuthProvider
)

func (a Authorization) String() string {
	switch a {
	case AuthProvider:
		return "Provider+"
	case AuthNotProvider:
		return "Not Provider+"
	case AuthNoAttestation:
		return "No Attestation"
	default:
		return fmt.Sprintf("Authorization(%d)", uint8(a))
	}
}

// Record is one ASPA record.  An empty Providers slice is an explicit negative
// attestation: the customer has an ASPA record, but authorizes no providers.
type Record struct {
	Customer  ASN
	Providers []ASN
}

// Table is a concurrent-safe Customer -> ProviderSet authorization table.
type Table struct {
	mu      sync.RWMutex
	records map[ASN]map[ASN]struct{}
}

// Validator is an alias for Table.
type Validator = Table

// ASPAResult is an alias for Result.
type ASPAResult = Result

// NeighborRelation is an alias for Relation.
type NeighborRelation = Relation

// NewTable returns an empty ASPA table.
func NewTable() *Table {
	return &Table{records: make(map[ASN]map[ASN]struct{})}
}

// New is an alias for NewTable.
func New() *Table { return NewTable() }

// NewValidator is an alias for NewTable.
func NewValidator() *Table { return NewTable() }

// Add replaces the provider set for customer.  A zero customer ASN, a zero
// provider ASN, or a provider equal to the customer is rejected.  Duplicate
// providers are removed.
func (t *Table) Add(customer ASN, providers ...ASN) error {
	if t == nil {
		return errors.New("aspa: nil table")
	}
	if customer == 0 {
		return errors.New("aspa: customer ASN must be non-zero")
	}
	set := make(map[ASN]struct{}, len(providers))
	for _, provider := range providers {
		if provider == 0 {
			return errors.New("aspa: provider ASN must be non-zero")
		}
		if provider == customer {
			return fmt.Errorf("aspa: AS%d cannot be its own provider", customer)
		}
		set[provider] = struct{}{}
	}

	t.mu.Lock()
	defer t.mu.Unlock()
	if t.records == nil {
		t.records = make(map[ASN]map[ASN]struct{})
	}
	t.records[customer] = set
	return nil
}

// AddRecord adds a Record.
func (t *Table) AddRecord(record Record) error {
	return t.Add(record.Customer, record.Providers...)
}

// Load adds every record, replacing existing entries.
func (t *Table) Load(records ...Record) error {
	for _, record := range records {
		if err := t.AddRecord(record); err != nil {
			return err
		}
	}
	return nil
}

// Remove deletes the ASPA record for customer.  It reports whether a record
// existed.
func (t *Table) Remove(customer ASN) bool {
	if t == nil {
		return false
	}
	t.mu.Lock()
	defer t.mu.Unlock()
	if _, ok := t.records[customer]; !ok {
		return false
	}
	delete(t.records, customer)
	return true
}

// Has reports whether an ASPA record exists for customer.  This distinguishes
// an explicitly empty record from a missing record.
func (t *Table) Has(customer ASN) bool {
	if t == nil {
		return false
	}
	t.mu.RLock()
	defer t.mu.RUnlock()
	_, ok := t.records[customer]
	return ok
}

// Providers returns a sorted copy of the provider set and whether a record
// exists.
func (t *Table) Providers(customer ASN) ([]ASN, bool) {
	if t == nil {
		return nil, false
	}
	t.mu.RLock()
	defer t.mu.RUnlock()
	set, ok := t.records[customer]
	if !ok {
		return nil, false
	}
	out := make([]ASN, 0, len(set))
	for provider := range set {
		out = append(out, provider)
	}
	sort.Slice(out, func(i, j int) bool { return out[i] < out[j] })
	return out, true
}

// Len returns the number of ASPA records.
func (t *Table) Len() int {
	if t == nil {
		return 0
	}
	t.mu.RLock()
	defer t.mu.RUnlock()
	return len(t.records)
}

// Clone returns an independent copy.
func (t *Table) Clone() *Table {
	out := NewTable()
	if t == nil {
		return out
	}
	t.mu.RLock()
	defer t.mu.RUnlock()
	for customer, set := range t.records {
		providers := make([]ASN, 0, len(set))
		for provider := range set {
			providers = append(providers, provider)
		}
		_ = out.Add(customer, providers...)
	}
	return out
}

// Authorized implements the ASPA provider-authorization function: it checks
// whether provider is an attested provider of customer.
func (t *Table) Authorized(customer, provider ASN) Authorization {
	if t == nil {
		return AuthNoAttestation
	}
	t.mu.RLock()
	defer t.mu.RUnlock()
	set, ok := t.records[customer]
	if !ok {
		return AuthNoAttestation
	}
	if _, ok := set[provider]; ok {
		return AuthProvider
	}
	return AuthNotProvider
}

// Outcome describes a verification in detail.
type Outcome struct {
	Result      Result
	Reason      string
	Hops        int
	MaxUpRamp   int
	MinUpRamp   int
	MaxDownRamp int
	MinDownRamp int
}

func (o Outcome) String() string {
	return fmt.Sprintf("%s (%s)", o.Result, o.Reason)
}

// VerifyPath verifies a path in normal BGP order.  See VerifySegments for
// segment-aware input.
func (t *Table) VerifyPath(path []ASN, from Relation) Result {
	return t.VerifyDetailed(path, from).Result
}

// Verify is an alias for VerifyPath.
func (t *Table) Verify(path []ASN, from Relation) Result { return t.VerifyPath(path, from) }

// VerifyDetailed returns the full Outcome for a path.
func (t *Table) VerifyDetailed(path []ASN, from Relation) Outcome {
	return t.VerifySegmentsDetailed([]Segment{{Type: ASSequence, ASNs: path}}, from)
}

// VerifySegments verifies a segmented AS_PATH.  Any AS_SET or AS_CONFED_SET
// segment makes the path Invalid.
func (t *Table) VerifySegments(segments []Segment, from Relation) Result {
	return t.VerifySegmentsDetailed(segments, from).Result
}

// VerifySegmentsDetailed returns the full Outcome for a segmented AS_PATH.
func (t *Table) VerifySegmentsDetailed(segments []Segment, from Relation) Outcome {
	path, reason := prepare(segments)
	if reason != "" {
		return Outcome{Result: Invalid, Reason: reason}
	}
	return t.verifyPrepared(path, from)
}

func (t *Table) verifyPrepared(path []ASN, from Relation) Outcome {
	n := len(path)
	out := Outcome{Hops: n - 1}
	if n == 1 {
		out.Result = Valid
		out.Reason = "single-AS path"
		out.MaxUpRamp, out.MinUpRamp = 1, 1
		out.MaxDownRamp, out.MinDownRamp = 1, 1
		return out
	}

	// up[i] checks the hop path[i] -> path[i+1] in the origin direction:
	// authorized(path[i+1], path[i]) asks whether path[i] is a provider of
	// path[i+1].  down[i] checks the same hop in the receiver direction:
	// authorized(path[i], path[i+1]) asks whether path[i+1] is a provider of
	// path[i].
	up := make([]Authorization, n-1)
	down := make([]Authorization, n-1)
	for i := 0; i < n-1; i++ {
		up[i] = t.Authorized(path[i+1], path[i])
		down[i] = t.Authorized(path[i], path[i+1])
	}

	maxUp, minUp := rampsFromOrigin(up, n)
	maxDown, minDown := rampsFromReceiver(down, n)
	out.MaxUpRamp, out.MinUpRamp = maxUp, minUp
	out.MaxDownRamp, out.MinDownRamp = maxDown, minDown

	switch from {
	case RelationCustomer, RelationPeer:
		// Routes from a customer or peer must be a pure up-ramp from the
		// origin: every hop must be an authorized customer-to-provider step.
		if maxUp < n {
			out.Result = Invalid
			out.Reason = "path is not a pure customer-to-provider up-ramp"
			return out
		}
		if minUp < n {
			out.Result = Unknown
			out.Reason = "missing ASPA attestation on the up-ramp"
			return out
		}
		out.Result = Valid
		out.Reason = "pure up-ramp"
		return out

	case RelationProvider:
		// From a provider, the path may go up to an apex and then down.
		if maxUp+maxDown < n {
			out.Result = Invalid
			out.Reason = "unexplained valley between up-ramp and down-ramp"
			return out
		}
		if minUp+minDown < n {
			out.Result = Unknown
			out.Reason = "missing ASPA attestation for the valley-free path"
			return out
		}

		// The minimum ramps may leave one hop uncovered between their
		// apexes.  A single lateral hop is permitted by ASPA, but if that
		// hop has missing data on either side it remains Unknown.
		covered := make([]bool, n-1)
		for i := n - minUp; i <= n-2; i++ {
			if i >= 0 && i < n-1 {
				covered[i] = true
			}
		}
		for i := 0; i <= minDown-2; i++ {
			if i >= 0 && i < n-1 {
				covered[i] = true
			}
		}
		for i := 0; i < n-1; i++ {
			if covered[i] {
				continue
			}
			if up[i] == AuthNoAttestation || down[i] == AuthNoAttestation {
				out.Result = Unknown
				out.Reason = "missing ASPA attestation for lateral hop"
				return out
			}
		}
		out.Result = Valid
		out.Reason = "valley-free up-ramp/down-ramp"
		return out

	default:
		out.Result = Invalid
		out.Reason = "unknown neighbor relation"
		return out
	}
}

func rampsFromOrigin(up []Authorization, n int) (max, min int) {
	max, min = n, n
	for i := n - 2; i >= 0; i-- {
		if up[i] == AuthNotProvider {
			max = n - i - 1
			break
		}
	}
	for i := n - 2; i >= 0; i-- {
		if up[i] != AuthProvider {
			min = n - i - 1
			break
		}
	}
	return max, min
}

func rampsFromReceiver(down []Authorization, n int) (max, min int) {
	max, min = n, n
	for i := 0; i < n-1; i++ {
		if down[i] == AuthNotProvider {
			max = i + 1
			break
		}
	}
	for i := 0; i < n-1; i++ {
		if down[i] != AuthProvider {
			min = i + 1
			break
		}
	}
	return max, min
}

// SegmentType is the BGP AS_PATH segment type.
type SegmentType uint8

const (
	// ASSequence is an ordered AS_SEQUENCE.
	ASSequence SegmentType = iota
	// ASSet is an unordered AS_SET, which ASPA verification rejects.
	ASSet
	// ASConfedSequence is an AS_CONFED_SEQUENCE.
	ASConfedSequence
	// ASConfedSet is an AS_CONFED_SET, which ASPA verification rejects.
	ASConfedSet
)

// Segment is one BGP AS_PATH segment.
type Segment struct {
	Type SegmentType
	ASNs []ASN
}

func prepare(segments []Segment) ([]ASN, string) {
	if len(segments) == 0 {
		return nil, "empty AS_PATH"
	}
	path := make([]ASN, 0)
	for _, segment := range segments {
		switch segment.Type {
		case ASSet, ASConfedSet:
			return nil, "AS_SET is not verifiable"
		case ASSequence, ASConfedSequence:
		default:
			return nil, "unknown AS_PATH segment type"
		}
		for _, asn := range segment.ASNs {
			if asn == 0 {
				return nil, "AS 0 in AS_PATH"
			}
			if len(path) > 0 && path[len(path)-1] == asn {
				continue
			}
			path = append(path, asn)
		}
	}
	if len(path) == 0 {
		return nil, "empty AS_PATH"
	}

	seen := make(map[ASN]struct{}, len(path))
	for _, asn := range path {
		if _, ok := seen[asn]; ok {
			return nil, "AS loop in AS_PATH"
		}
		seen[asn] = struct{}{}
	}
	return path, ""
}

// VerifyPath is the package-level form of Table.VerifyPath.
func VerifyPath(t *Table, path []ASN, from Relation) Result {
	return t.VerifyPath(path, from)
}

// Verify is an alias for VerifyPath.
func Verify(t *Table, path []ASN, from Relation) Result {
	return t.VerifyPath(path, from)
}

// VerifySegments is the package-level form of Table.VerifySegments.
func VerifySegments(t *Table, segments []Segment, from Relation) Result {
	return t.VerifySegments(segments, from)
}

// VerifyDetailed is the package-level form of Table.VerifyDetailed.
func VerifyDetailed(t *Table, path []ASN, from Relation) Outcome {
	return t.VerifyDetailed(path, from)
}
