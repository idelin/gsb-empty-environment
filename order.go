package flowspec

import (
	"net/netip"
	"sort"
)

// CompareRules implements the deterministic total-ordering procedure of
// RFC 8955 §5.1. The result is independent of arrival time, neighbour identity
// or any prefix-length heuristic:
//
//  1. The address family is the outermost key (IPv4 before IPv6), purely to
//     make comparison a total order across families.
//  2. Component types are examined in strictly ascending order 1..12. A rule
//     that carries the examined component type is more specific at this
//     type and therefore sorts before (has higher priority than) a rule
//     that does not carry it.
//  3. Prefix components (types 1 and 2) are compared lexicographically over
//     the bits of the common prefix; when all shared bits are equal the
//     longer, more-specific prefix sorts first ("longer prefix priority").
//  4. Non-prefix components of equal type are compared by the binary
//     (lexicographic) order of their full encoded value octet string.
//
// It returns -1, 0 or +1 when a sorts before, equal to, or after b.
func CompareRules(a, b *Rule) int {
	if a == b {
		return 0
	}
	switch {
	case a.AFI < b.AFI:
		return -1
	case a.AFI > b.AFI:
		return 1
	}
	for typ := uint8(TypeDstPrefix); typ <= MaxComponentType; typ++ {
		ca, inA := a.Component(typ)
		cb, inB := b.Component(typ)
		switch {
		case !inA && inB:
			return 1
		case inA && !inB:
			return -1
		case !inA && !inB:
			continue
		}
		if c := compareComponent(ca, cb); c != 0 {
			return c
		}
	}
	return 0
}

// compareComponent compares two components known to share the same type.
func compareComponent(a, b Component) int {
	if a.Type == TypeDstPrefix || a.Type == TypeSrcPrefix {
		return comparePrefix(a.Prefix, b.Prefix)
	}
	return compareBytes(encodeForOrder(a), encodeForOrder(b))
}

// encodeForOrder renders the canonical value bytes of a non-prefix component
// so that two such components can be compared as binary strings per §5.1.
func encodeForOrder(c Component) []byte {
	body, err := marshalOperands(c)
	if err != nil {
		// A decoded component always re-encodes; fall back to a deterministic
		// rendering rather than panic on defensive copies.
		var raw []byte
		for _, op := range c.Operands {
			raw = append(raw, op.Value...)
			raw = append(raw, op.Mask...)
		}
		return raw
	}
	return body
}

// comparePrefix compares two prefixes lexicographically over their common
// prefix bits, breaking the "one is a strict prefix of the other" case in
// favour of the longer (more-specific) prefix sorting first.
func comparePrefix(a, b netip.Prefix) int {
	ab := a.Masked().Addr().AsSlice()
	bb := b.Masked().Addr().AsSlice()
	minBits := a.Bits()
	if b.Bits() < minBits {
		minBits = b.Bits()
	}
	for i := 0; i < minBits; i++ {
		abBit := bitAt(ab, i)
		bBit := bitAt(bb, i)
		if abBit != bBit {
			if abBit == 0 {
				return -1
			}
			return 1
		}
	}
	switch {
	case a.Bits() < b.Bits():
		return 1
	case a.Bits() > b.Bits():
		return -1
	default:
		return 0
	}
}

// bitAt returns the bit at position idx (0 = most significant) of raw.
func bitAt(raw []byte, idx int) byte {
	return (raw[idx/8] >> (7 - uint(idx%8))) & 1
}

// compareBytes is unsigned lexicographic order, with a shorter slice that is a
// prefix of the longer one sorting first.
func compareBytes(a, b []byte) int {
	n := len(a)
	if len(b) < n {
		n = len(b)
	}
	for i := 0; i < n; i++ {
		switch {
		case a[i] < b[i]:
			return -1
		case a[i] > b[i]:
			return 1
		}
	}
	switch {
	case len(a) < len(b):
		return -1
	case len(a) > len(b):
		return 1
	default:
		return 0
	}
}

// SortRules orders rules in place according to the RFC 8955 §5.1 total order.
// The sort is stable, leaving equal rules in their original relative order.
func SortRules(rules []*Rule) {
	sort.SliceStable(rules, func(i, j int) bool {
		return CompareRules(rules[i], rules[j]) < 0
	})
}
