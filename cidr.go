package cilium

import (
	"errors"
	"fmt"
	"net"
	"sort"
	"strings"
)

var (
	// ErrInvalidCIDR indicates a malformed or non-canonical CIDR.
	ErrInvalidCIDR = errors.New("cilium: invalid CIDR")
	// ErrCIDRFamilyMismatch indicates an IPv4 CIDR mixed with an IPv6 except.
	ErrCIDRFamilyMismatch = errors.New("cilium: CIDR address family mismatch")
)

// CIDRSelector is an L3 peer expressed as a CIDR with optional excluded
// subnets. The compiler subtracts every except and assigns an identity to each
// resulting disjoint prefix.
type CIDRSelector struct {
	CIDR   string
	Except []string
}

// ParseCIDRSelector validates a selector and its exclusions.
func ParseCIDRSelector(cidr string, except ...string) (CIDRSelector, error) {
	selector := CIDRSelector{CIDR: cidr, Except: append([]string(nil), except...)}
	if err := selector.Validate(); err != nil {
		return CIDRSelector{}, err
	}
	return selector, nil
}

// Validate checks all CIDRs and ensures every except has the same address
// family as the parent.
func (selector CIDRSelector) Validate() error {
	parent, err := ParseCIDR(selector.CIDR)
	if err != nil {
		return err
	}
	for _, except := range selector.Except {
		excluded, err := ParseCIDR(except)
		if err != nil {
			return fmt.Errorf("except %q: %w", except, err)
		}
		if cidrFamily(parent) != cidrFamily(excluded) {
			return fmt.Errorf("%w: %s and %s", ErrCIDRFamilyMismatch, selector.CIDR, except)
		}
	}
	return nil
}

// ParseCIDR parses and canonicalizes a CIDR prefix.
func ParseCIDR(cidr string) (*net.IPNet, error) {
	_, network, err := net.ParseCIDR(strings.TrimSpace(cidr))
	if err != nil {
		return nil, fmt.Errorf("%w: %s: %v", ErrInvalidCIDR, cidr, err)
	}
	return canonicalPrefix(network), nil
}

// CIDRMinusExcept returns the minimal prefix cover of cidr after removing all
// except prefixes. The result contains no overlapping or mergeable prefixes.
func CIDRMinusExcept(cidr string, excepts []string) ([]*net.IPNet, error) {
	parent, err := ParseCIDR(cidr)
	if err != nil {
		return nil, err
	}
	excluded := make([]*net.IPNet, 0, len(excepts))
	for _, except := range excepts {
		prefix, err := ParseCIDR(except)
		if err != nil {
			return nil, fmt.Errorf("except %q: %w", except, err)
		}
		if cidrFamily(parent) != cidrFamily(prefix) {
			return nil, fmt.Errorf("%w: %s and %s", ErrCIDRFamilyMismatch, cidr, except)
		}
		excluded = append(excluded, prefix)
	}
	return CIDRMinus(parent, excluded...), nil
}

// CIDRMinusExceptStrings is a convenience wrapper returning canonical strings.
func CIDRMinusExceptStrings(cidr string, excepts []string) ([]string, error) {
	prefixes, err := CIDRMinusExcept(cidr, excepts)
	if err != nil {
		return nil, err
	}
	return PrefixStrings(prefixes), nil
}

// CIDRMinus subtracts prefix-shaped exclusions from parent. Any exclusion that
// fully contains parent removes it; exclusions outside parent are ignored.
func CIDRMinus(parent *net.IPNet, excepts ...*net.IPNet) []*net.IPNet {
	if parent == nil {
		return nil
	}
	parent = canonicalPrefix(parent)
	if parent == nil {
		return nil
	}
	normalized := make([]*net.IPNet, 0, len(excepts))
	for _, except := range excepts {
		if except == nil {
			continue
		}
		except = canonicalPrefix(except)
		if except == nil {
			continue
		}
		if cidrFamily(parent) != cidrFamily(except) {
			continue
		}
		normalized = append(normalized, except)
	}

	out := subtractPrefix(parent, normalized)
	sortPrefixes(out)
	return out
}

func subtractPrefix(prefix *net.IPNet, excludes []*net.IPNet) []*net.IPNet {
	active := make([]*net.IPNet, 0, len(excludes))
	for _, exclude := range excludes {
		if !cidrsOverlap(prefix, exclude) {
			continue
		}
		if cidrContains(exclude, prefix) {
			return nil
		}
		active = append(active, exclude)
	}
	if len(active) == 0 {
		return []*net.IPNet{prefix}
	}

	ones, bits := prefix.Mask.Size()
	if ones == bits {
		return []*net.IPNet{prefix}
	}

	left, right := splitPrefix(prefix)
	out := subtractPrefix(left, active)
	out = append(out, subtractPrefix(right, active)...)
	return out
}

// PrefixStrings renders prefixes in canonical form.
func PrefixStrings(prefixes []*net.IPNet) []string {
	out := make([]string, 0, len(prefixes))
	for _, prefix := range prefixes {
		if prefix == nil {
			continue
		}
		canonical := canonicalPrefix(prefix)
		if canonical == nil {
			continue
		}
		out = append(out, canonical.String())
	}
	return out
}

func canonicalPrefix(prefix *net.IPNet) *net.IPNet {
	if prefix == nil {
		return nil
	}
	ones, bits := prefix.Mask.Size()
	if ones < 0 || (bits != 32 && bits != 128) || ones > bits {
		return nil
	}
	if ip4 := prefix.IP.To4(); ip4 != nil && bits == 32 {
		return &net.IPNet{IP: ip4.Mask(prefix.Mask), Mask: net.CIDRMask(ones, 32)}
	}
	if bits != 128 {
		return nil
	}
	ip := prefix.IP.To16()
	if ip == nil {
		return nil
	}
	return &net.IPNet{IP: ip.Mask(prefix.Mask), Mask: net.CIDRMask(ones, bits)}
}

func cidrFamily(prefix *net.IPNet) int {
	if prefix == nil {
		return 0
	}
	_, bits := prefix.Mask.Size()
	if bits == 32 {
		return 4
	}
	if bits == 128 {
		return 6
	}
	return 0
}

func cidrContains(parent, child *net.IPNet) bool {
	if parent == nil || child == nil || cidrFamily(parent) != cidrFamily(child) {
		return false
	}
	parentOnes, _ := parent.Mask.Size()
	childOnes, _ := child.Mask.Size()
	return parentOnes <= childOnes && parent.Contains(child.IP)
}

func cidrsOverlap(a, b *net.IPNet) bool {
	return cidrContains(a, b) || cidrContains(b, a)
}

func splitPrefix(prefix *net.IPNet) (*net.IPNet, *net.IPNet) {
	ones, bits := prefix.Mask.Size()
	parent := canonicalPrefix(prefix)
	mask := net.CIDRMask(ones+1, bits)
	leftIP := append(net.IP(nil), parent.IP...)
	left := &net.IPNet{IP: leftIP.Mask(mask), Mask: mask}
	rightIP := append(net.IP(nil), parent.IP...)
	byteIndex := ones / 8
	bitIndex := 7 - (ones % 8)
	if byteIndex >= 0 && byteIndex < len(rightIP) {
		rightIP[byteIndex] |= 1 << uint(bitIndex)
	}
	right := &net.IPNet{IP: rightIP.Mask(mask), Mask: mask}
	return left, right
}

func sortPrefixes(prefixes []*net.IPNet) {
	sort.Slice(prefixes, func(i, j int) bool {
		cmp := compareIP(prefixes[i].IP, prefixes[j].IP)
		if cmp != 0 {
			return cmp < 0
		}
		iOnes, _ := prefixes[i].Mask.Size()
		jOnes, _ := prefixes[j].Mask.Size()
		return iOnes < jOnes
	})
}

func compareIP(a, b net.IP) int {
	a = a.To16()
	b = b.To16()
	for i := 0; i < len(a) && i < len(b); i++ {
		if a[i] < b[i] {
			return -1
		}
		if a[i] > b[i] {
			return 1
		}
	}
	return 0
}

// CIDRLabels is the canonical label set used for a policy-derived CIDR
// identity.
func CIDRLabels(cidr string) LabelSet {
	prefix, err := ParseCIDR(cidr)
	if err != nil {
		return LabelSet{"reserved:cidr": cidr}
	}
	return LabelSet{"reserved:cidr": prefix.String()}
}
