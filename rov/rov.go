// Package rov implements RFC 6811 Route Origin Validation (ROV) over an
// IPv4/IPv6 prefix trie.
//
// The validation result is deliberately three-valued:
//
//	Valid     - at least one covering ROA authorizes the origin for the route
//	Invalid   - the route is covered by a ROA but no covering ROA authorizes it
//	NotFound  - no ROA covers the route
//
// An AS 0 ROA is a negative attestation.  When an AS 0 ROA prefix contains the
// route prefix, the route is Invalid even if another ROA would otherwise make
// it Valid.  AS 0 marks the ROA prefix and all more-specific prefixes; its
// maxLength does not weaken that negative attestation.
package rov

import (
	"errors"
	"fmt"
	"net/netip"
	"sync"
)

// Result is the RFC 6811 validation state of a route.
type Result uint8

const (
	// NotFound means that no ROA covers the route prefix.
	NotFound Result = iota
	// Valid means that at least one covering ROA authorizes the origin ASN
	// for the route prefix length.
	Valid
	// Invalid means that the route is covered by at least one ROA, but no
	// covering ROA authorizes the origin ASN for the route prefix length.
	Invalid
)

func (r Result) String() string {
	switch r {
	case Valid:
		return "Valid"
	case Invalid:
		return "Invalid"
	case NotFound:
		return "NotFound"
	default:
		return fmt.Sprintf("Result(%d)", uint8(r))
	}
}

// ROA is a single Route Origin Authorization.
//
// MaxLength is the longest route prefix length authorized by the ROA.  A
// MaxLength of zero is treated as "the prefix length" for non-zero prefixes,
// which matches the effective meaning of an omitted maxLength field in an RPKI
// ROA.
type ROA struct {
	Prefix    netip.Prefix
	MaxLength uint8
	ASN       uint32
}

// String implements fmt.Stringer.
func (r ROA) String() string {
	return fmt.Sprintf("%s maxLength %d AS%d", r.Prefix, r.MaxLength, r.ASN)
}

// Table is a concurrent-safe IPv4/IPv6 ROA store backed by a binary prefix
// trie.  Lookups visit only the ROAs on the query prefix's ancestor path.
type Table struct {
	mu     sync.RWMutex
	root4  *trieNode
	root6  *trieNode
	length int
}

// Validator is an alias for Table.
type Validator = Table

// ValidationResult is an alias for Result.
type ValidationResult = Result

type trieNode struct {
	child [2]*trieNode
	roas  map[roaKey]ROA
}

type roaKey struct {
	maxLength uint8
	asn       uint32
}

// NewTable returns an empty ROA table.
func NewTable() *Table {
	return &Table{
		root4: &trieNode{},
		root6: &trieNode{},
	}
}

// New is an alias for NewTable.
func New() *Table { return NewTable() }

// NewValidator is an alias for NewTable.
func NewValidator() *Table { return NewTable() }

// Add inserts a ROA.  Adding an identical ROA is idempotent.  The ROA prefix is
// masked to its prefix length before insertion.
func (t *Table) Add(roa ROA) error {
	normalized, err := normalizeROA(roa)
	if err != nil {
		return err
	}

	t.mu.Lock()
	defer t.mu.Unlock()
	t.ensureRoots()

	root := t.root4
	if normalized.Prefix.Addr().Is6() {
		root = t.root6
	}
	addr := normalized.Prefix.Addr()
	bits := normalized.Prefix.Bits()
	node := root
	for i := 0; i < bits; i++ {
		b := addrBit(addr, i)
		next := node.child[b]
		if next == nil {
			next = &trieNode{}
			node.child[b] = next
		}
		node = next
	}
	if node.roas == nil {
		node.roas = make(map[roaKey]ROA)
	}
	key := roaKey{maxLength: normalized.MaxLength, asn: normalized.ASN}
	if _, exists := node.roas[key]; exists {
		return nil
	}
	node.roas[key] = normalized
	t.length++
	return nil
}

// AddROA is an alias for Add.
func (t *Table) AddROA(roa ROA) error { return t.Add(roa) }

// AddPrefix inserts a ROA from a prefix, maxLength, and ASN.
func (t *Table) AddPrefix(prefix netip.Prefix, maxLength uint8, asn uint32) error {
	return t.Add(ROA{Prefix: prefix, MaxLength: maxLength, ASN: asn})
}

// AddString parses an IP prefix and inserts the resulting ROA.
func (t *Table) AddString(prefix string, maxLength uint8, asn uint32) error {
	p, err := netip.ParsePrefix(prefix)
	if err != nil {
		return fmt.Errorf("rov: parse prefix %q: %w", prefix, err)
	}
	return t.Add(ROA{Prefix: p, MaxLength: maxLength, ASN: asn})
}

// Remove deletes a ROA.  It reports whether the exact ROA was present.
func (t *Table) Remove(roa ROA) bool {
	normalized, err := normalizeROA(roa)
	if err != nil {
		return false
	}

	t.mu.Lock()
	defer t.mu.Unlock()
	if t.root4 == nil || t.root6 == nil {
		return false
	}

	root := t.root4
	if normalized.Prefix.Addr().Is6() {
		root = t.root6
	}
	addr := normalized.Prefix.Addr()
	bits := normalized.Prefix.Bits()
	removed := removeROA(root, addr, bits, 0, roaKey{
		maxLength: normalized.MaxLength,
		asn:       normalized.ASN,
	})
	if removed {
		t.length--
	}
	return removed
}

func removeROA(node *trieNode, addr netip.Addr, bits, depth int, key roaKey) bool {
	if node == nil {
		return false
	}
	if depth == bits {
		if _, ok := node.roas[key]; !ok {
			return false
		}
		delete(node.roas, key)
		if len(node.roas) == 0 {
			node.roas = nil
		}
		return true
	}
	b := addrBit(addr, depth)
	if !removeROA(node.child[b], addr, bits, depth+1, key) {
		return false
	}
	if emptyNode(node.child[b]) {
		node.child[b] = nil
	}
	return true
}

func emptyNode(n *trieNode) bool {
	return n == nil || (n.child[0] == nil && n.child[1] == nil && len(n.roas) == 0)
}

// Len returns the number of distinct ROAs in the table.
func (t *Table) Len() int {
	t.mu.RLock()
	defer t.mu.RUnlock()
	return t.length
}

// Count is an alias for Len.
func (t *Table) Count() int { return t.Len() }

// Validate performs RFC 6811 ROV for prefix and origin.  An invalid input
// prefix yields NotFound; use ValidatePrefix when an error is desired.
func (t *Table) Validate(prefix netip.Prefix, origin uint32) Result {
	result, _ := t.ValidatePrefix(prefix, origin)
	return result
}

// Lookup is an alias for Validate.
func (t *Table) Lookup(prefix netip.Prefix, origin uint32) Result {
	return t.Validate(prefix, origin)
}

// ValidatePrefix performs RFC 6811 ROV and reports malformed input.
func (t *Table) ValidatePrefix(prefix netip.Prefix, origin uint32) (Result, error) {
	if !prefix.IsValid() || prefix.Addr().Zone() != "" {
		return NotFound, errors.New("rov: invalid prefix")
	}
	bits := prefix.Bits()
	if bits < 0 || bits > prefix.Addr().BitLen() {
		return NotFound, errors.New("rov: invalid prefix length")
	}
	prefix = prefix.Masked()

	t.mu.RLock()
	defer t.mu.RUnlock()
	if t.root4 == nil || t.root6 == nil {
		return NotFound, nil
	}

	root := t.root4
	if prefix.Addr().Is6() {
		root = t.root6
	}

	covered := false
	authorized := false
	as0Blocked := false

	// Walk the query prefix explicitly.  The root corresponds to /0.
	node := root
	inspect := func(n *trieNode) {
		if n == nil {
			return
		}
		for _, roa := range n.roas {
			covered = true
			if roa.ASN == 0 {
				// AS0 is a negative attestation for the ROA prefix and
				// every more-specific prefix.
				as0Blocked = true
				continue
			}
			if bits > int(roa.MaxLength) {
				continue
			}
			if origin != 0 && roa.ASN == origin {
				authorized = true
			}
		}
	}
	inspect(root)
	addr := prefix.Addr()
	for i := 0; i < bits; i++ {
		node = node.child[addrBit(addr, i)]
		if node == nil {
			break
		}
		inspect(node)
	}

	switch {
	case as0Blocked:
		return Invalid, nil
	case authorized:
		return Valid, nil
	case covered:
		return Invalid, nil
	default:
		return NotFound, nil
	}
}

// ValidateString parses prefix and performs ROV.
func (t *Table) ValidateString(prefix string, origin uint32) (Result, error) {
	p, err := netip.ParsePrefix(prefix)
	if err != nil {
		return NotFound, fmt.Errorf("rov: parse prefix %q: %w", prefix, err)
	}
	return t.ValidatePrefix(p, origin)
}

func (t *Table) ensureRoots() {
	if t.root4 == nil {
		t.root4 = &trieNode{}
	}
	if t.root6 == nil {
		t.root6 = &trieNode{}
	}
}

func normalizeROA(roa ROA) (ROA, error) {
	p := roa.Prefix
	if !p.IsValid() || p.Addr().Zone() != "" {
		return ROA{}, errors.New("rov: invalid ROA prefix")
	}
	bits := p.Bits()
	if bits < 0 || bits > p.Addr().BitLen() {
		return ROA{}, errors.New("rov: invalid ROA prefix length")
	}
	p = p.Masked()
	maxLength := int(roa.MaxLength)
	if maxLength == 0 && bits > 0 {
		maxLength = bits
	}
	if maxLength < bits {
		return ROA{}, fmt.Errorf("rov: maxLength %d is shorter than prefix length %d", maxLength, bits)
	}
	if maxLength > p.Addr().BitLen() {
		return ROA{}, fmt.Errorf("rov: maxLength %d exceeds address family width %d", maxLength, p.Addr().BitLen())
	}
	roa.Prefix = p
	roa.MaxLength = uint8(maxLength)
	return roa, nil
}

func addrBit(addr netip.Addr, bit int) int {
	if addr.Is4() {
		a := addr.As4()
		return int((a[bit/8] >> (7 - uint(bit%8))) & 1)
	}
	a := addr.As16()
	return int((a[bit/8] >> (7 - uint(bit%8))) & 1)
}
