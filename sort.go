package happyeyeballs

import (
	"net"
	"sort"
)

// policyEntry is one row of the RFC 6724 section 2.1 default address
// selection policy table.
type policyEntry struct {
	prefix     *net.IPNet
	precedence int
	label      int
}

// defaultPolicyTable is the RFC 6724 default policy table, in no particular
// match order; RFC6724Rank applies longest-prefix matching.
var defaultPolicyTable = []policyEntry{
	mustPolicyEntry("::1/128", 50, 0),
	mustPolicyEntry("::/0", 40, 1),
	mustPolicyEntry("::ffff:0:0/96", 35, 4),
	mustPolicyEntry("2002::/16", 30, 2),
	mustPolicyEntry("2001::/32", 5, 5),
}

func mustPolicyEntry(cidr string, precedence, label int) policyEntry {
	_, network, err := net.ParseCIDR(cidr)
	if err != nil {
		panic("happyeyeballs: invalid built-in policy prefix " + cidr)
	}
	return policyEntry{prefix: network, precedence: precedence, label: label}
}

// RFC6724Rank returns the (precedence, label) assigned to ip by the RFC
// 6724 default policy table via longest-prefix match. IPv6 global addresses
// rank above IPv4-mapped/IPv4 addresses; loopback ranks highest; Teredo
// ranks lowest. Unknown/nil addresses return (0, -1).
func RFC6724Rank(ip net.IP) (precedence int, label int) {
	if ip == nil {
		return 0, -1
	}
	normalized := ip.To16()
	if normalized == nil {
		return 0, -1
	}
	best := -1
	bestPrefixBits := -1
	for i := range defaultPolicyTable {
		entry := &defaultPolicyTable[i]
		if !entry.prefix.Contains(normalized) {
			continue
		}
		bits, _ := entry.prefix.Mask.Size()
		if bits > bestPrefixBits {
			bestPrefixBits = bits
			best = i
		}
	}
	if best < 0 {
		return 0, -1
	}
	return defaultPolicyTable[best].precedence, defaultPolicyTable[best].label
}

// SortAddresses orders candidates for dialing.
//
// First it applies the RFC 6724 default policy precedence as a stable sort
// (so resolver order is preserved within equal precedence). It then applies
// address-family alternation: families are drained from per-family queues
// that retain the RFC 6724 order, and blocks of at most maxRun consecutive
// same-family candidates are emitted, always starting with IPv6 when both
// families are present.
//
// maxRun == 0 selects DefaultMaxConsecutiveSameFamily (strict alternation);
// maxRun < 0 disables alternation and returns the pure RFC 6724 ordering.
// The input slice is not modified.
func SortAddresses(addresses []Address, maxRun int) []Address {
	if len(addresses) == 0 {
		return nil
	}
	ranked := make([]Address, len(addresses))
	copy(ranked, addresses)
	sort.SliceStable(ranked, func(i, j int) bool {
		pi, _ := RFC6724Rank(ranked[i].IP)
		pj, _ := RFC6724Rank(ranked[j].IP)
		return pi > pj
	})
	if maxRun < 0 {
		return ranked
	}
	if maxRun == 0 {
		maxRun = DefaultMaxConsecutiveSameFamily
	}
	return alternateFamilies(ranked, maxRun)
}

// alternateFamilies merges RFC 6724-ranked addresses into family blocks with
// runs bounded by maxRun whenever the other family still has candidates.
func alternateFamilies(ranked []Address, maxRun int) []Address {
	queues := make(map[Family][]Address, 3)
	for _, address := range ranked {
		family := address.Family()
		queues[family] = append(queues[family], address)
	}

	out := make([]Address, 0, len(ranked))
	last := FamilyUnknown
	run := 0
	for len(out) < len(ranked) {
		pick := chooseFamily(last, run, maxRun, queues)
		queue := queues[pick]
		address := queue[0]
		queues[pick] = queue[1:]
		if pick == last {
			run++
		} else {
			run = 1
			last = pick
		}
		out = append(out, address)
	}
	return out
}

// familyPreference orders families when choosing a fresh block: IPv6 first,
// then IPv4, then unrecognized addresses.
var familyPreference = [3]Family{FamilyIPv6, FamilyIPv4, FamilyUnknown}

func chooseFamily(last Family, run, maxRun int, queues map[Family][]Address) Family {
	nonEmpty := func(family Family) bool { return len(queues[family]) > 0 }

	if last == FamilyUnknown {
		for _, family := range familyPreference {
			if nonEmpty(family) {
				return family
			}
		}
		return FamilyUnknown
	}

	// Keep filling the current block until the run cap is reached or the
	// current family queue is exhausted.
	if run < maxRun && nonEmpty(last) {
		return last
	}

	// Prefer switching to a different family, IPv6 first.
	for _, family := range familyPreference {
		if family != last && nonEmpty(family) {
			return family
		}
	}

	// Only the previous family (or no family at all) remains.
	if nonEmpty(last) {
		return last
	}
	for _, family := range familyPreference {
		if nonEmpty(family) {
			return family
		}
	}
	return FamilyUnknown
}
