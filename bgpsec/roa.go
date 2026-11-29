package bgpsec

import (
	"net/netip"
	"sync"
)

// ROA is one Route Origin Authorization payload entry: an AS is authorized to
// originate prefix, with announcements permitted up to MaxLength. A zero
// MaxLength means the ROA authorizes only the exact prefix length.
type ROA struct {
	Prefix    netip.Prefix
	MaxLength int
	ASN       uint32
}

// NewROA constructs a validated ROA record.
func NewROA(prefix netip.Prefix, maxLength int, asn uint32) (*ROA, error) {
	prefix = prefix.Masked()
	bits := prefix.Bits()
	maxBits := 32
	if prefix.Addr().Is6() {
		maxBits = 128
	}
	if maxLength == 0 {
		maxLength = bits
	}
	if maxLength < bits || maxLength > maxBits {
		return nil, ErrBadROA
	}
	return &ROA{Prefix: prefix, MaxLength: maxLength, ASN: asn}, nil
}

// ValidationResult is the RFC 6811 route origin validation state.
type ValidationResult int

const (
	// NotFound means no ROA covers the announced prefix.
	NotFound ValidationResult = iota
	// Valid means at least one covering ROA authorizes the origin AS within
	// its maxLength.
	Valid
	// Invalid means covering ROAs exist but none authorize the announcement.
	Invalid
)

// String returns the conventional RPKI state name.
func (v ValidationResult) String() string {
	switch v {
	case Valid:
		return "Valid"
	case Invalid:
		return "Invalid"
	default:
		return "NotFound"
	}
}

// trieNode is a binary radix node keyed by prefix bits. ROAs are stored on
// the node matching their (masked) prefix; a lookup walks the announced
// prefix bit by bit and collects every covering ROA along the path.
type trieNode struct {
	children [2]*trieNode
	roas     []*ROA
}

// ROAEngine is a concurrency-safe in-memory ROA table. The RWMutex allows
// many concurrent Validate reads while Add/Delete/ReplaceAll hot updates are
// serialized; ReplaceAll additionally supports atomic whole-table swaps so
// readers never observe a partially rebuilt table.
type ROAEngine struct {
	mu   sync.RWMutex
	root *trieNode
	size int
}

// NewROAEngine creates an empty engine.
func NewROAEngine() *ROAEngine {
	return &ROAEngine{root: &trieNode{}}
}

// AddROA inserts a validated ROA record.
func (e *ROAEngine) AddROA(roa *ROA) error {
	if roa == nil {
		return ErrBadROA
	}
	record, err := NewROA(roa.Prefix, roa.MaxLength, roa.ASN)
	if err != nil {
		return err
	}
	e.mu.Lock()
	defer e.mu.Unlock()
	node := e.walkForWrite(record.Prefix)
	node.roas = append(node.roas, record)
	e.size++
	return nil
}

// DeleteROA removes the first ROA equal to the supplied record. It reports
// whether a record was removed.
func (e *ROAEngine) DeleteROA(roa ROA) bool {
	e.mu.Lock()
	defer e.mu.Unlock()

	node := e.root
	bits := roa.Prefix.Masked().Bits()
	raw := roa.Prefix.Addr().AsSlice()
	for bitIndex := 0; bitIndex < bits; bitIndex++ {
		bit := int((raw[bitIndex/8] >> (7 - uint(bitIndex%8))) & 1)
		next := node.children[bit]
		if next == nil {
			return false
		}
		node = next
	}
	for i, candidate := range node.roas {
		if candidate.ASN == roa.ASN &&
			candidate.MaxLength == effectiveMaxLength(roa) &&
			candidate.Prefix == roa.Prefix.Masked() {
			node.roas = append(node.roas[:i], node.roas[i+1:]...)
			e.size--
			return true
		}
	}
	return false
}

// ReplaceAll atomically swaps the entire ROA table, implementing a safe hot
// reload. In-flight readers keep using the previous trie until they acquire
// the lock again, so a half-built table is never observable.
func (e *ROAEngine) ReplaceAll(roas []*ROA) error {
	newRoot := &trieNode{}
	count := 0
	for _, roa := range roas {
		if roa == nil {
			return ErrBadROA
		}
		record, err := NewROA(roa.Prefix, roa.MaxLength, roa.ASN)
		if err != nil {
			return err
		}
		node := insertInto(newRoot, record.Prefix)
		node.roas = append(node.roas, record)
		count++
	}
	e.mu.Lock()
	e.root = newRoot
	e.size = count
	e.mu.Unlock()
	return nil
}

// Size returns the number of stored ROA records.
func (e *ROAEngine) Size() int {
	e.mu.RLock()
	defer e.mu.RUnlock()
	return e.size
}

// Snapshot returns a deep copy of the current table for offline analysis.
func (e *ROAEngine) Snapshot() []ROA {
	e.mu.RLock()
	defer e.mu.RUnlock()
	out := make([]ROA, 0, e.size)
	collectROAs(e.root, &out)
	return out
}

// Validate applies RFC 6811 section 4 to an announced prefix and origin AS.
// A ROA covers the announcement when its prefix is an ancestor (or equal) of
// the announced prefix; it authorizes the announcement only when the
// announced length is within maxLength and the origin AS matches exactly.
func (e *ROAEngine) Validate(prefix netip.Prefix, originAS uint32) ValidationResult {
	prefix = prefix.Masked()
	bits := prefix.Bits()
	raw := prefix.Addr().AsSlice()

	e.mu.RLock()
	defer e.mu.RUnlock()

	node := e.root
	hasCovering := false
	for bitIndex := 0; ; bitIndex++ {
		for _, roa := range node.roas {
			if !sameFamily(roa.Prefix, prefix) {
				continue
			}
			hasCovering = true
			if roa.ASN == originAS && bits <= roa.MaxLength {
				return Valid
			}
		}
		if bitIndex >= bits {
			break
		}
		bit := int((raw[bitIndex/8] >> (7 - uint(bitIndex%8))) & 1)
		next := node.children[bit]
		if next == nil {
			break
		}
		node = next
	}
	if hasCovering {
		return Invalid
	}
	return NotFound
}

// ValidatePrefix is a convenience wrapper accepting a textual CIDR.
func (e *ROAEngine) ValidatePrefix(cidr string, originAS uint32) (ValidationResult, error) {
	prefix, err := netip.ParsePrefix(cidr)
	if err != nil {
		return NotFound, err
	}
	return e.Validate(prefix, originAS), nil
}

// walkForWrite descends the trie creating missing nodes for a prefix.
func (e *ROAEngine) walkForWrite(prefix netip.Prefix) *trieNode {
	return insertInto(e.root, prefix)
}

func insertInto(root *trieNode, prefix netip.Prefix) *trieNode {
	node := root
	bits := prefix.Bits()
	raw := prefix.Addr().AsSlice()
	for bitIndex := 0; bitIndex < bits; bitIndex++ {
		bit := int((raw[bitIndex/8] >> (7 - uint(bitIndex%8))) & 1)
		if node.children[bit] == nil {
			node.children[bit] = &trieNode{}
		}
		node = node.children[bit]
	}
	return node
}

func collectROAs(node *trieNode, out *[]ROA) {
	for _, roa := range node.roas {
		*out = append(*out, *roa)
	}
	for _, child := range node.children {
		if child != nil {
			collectROAs(child, out)
		}
	}
}

func sameFamily(a, b netip.Prefix) bool {
	return a.Addr().Is4() == b.Addr().Is4()
}

func effectiveMaxLength(roa ROA) int {
	if roa.MaxLength == 0 {
		return roa.Prefix.Bits()
	}
	return roa.MaxLength
}
