package cilium

import (
	"fmt"
	"sort"
	"strings"
)

// MapEntry is one compact (identity, protocol, port range) verdict entry.
type MapEntry struct {
	Identity Identity
	Protocol Protocol
	Ports    PortRange
	Verdict  Verdict
}

// PolicyMapKey is the lookup key of a compact policy table entry.
type PolicyMapKey struct {
	Identity Identity
	Protocol Protocol
	Ports    PortRange
}

func (entry MapEntry) String() string {
	return fmt.Sprintf("%d/%s/%s=%s", entry.Identity, entry.Protocol, entry.Ports, entry.Verdict)
}

type groupKey struct {
	identity Identity
	protocol Protocol
}

type portInterval struct {
	start int
	end   int
}

type verdictRanges struct {
	allow []portInterval
	deny  []portInterval
}

// PolicyMap is an immutable compiled policy lookup table for one endpoint and
// one direction. Deny entries take absolute precedence over allow entries.
type PolicyMap struct {
	defaultDeny bool
	groups      map[groupKey]verdictRanges
	entries     []MapEntry
}

type policyConstraint struct {
	identity Identity
	protocol Protocol
	ports    []portInterval
	verdict  Verdict
}

// NewPolicyMap builds a policy map from explicit entries. Overlapping allow and
// deny ranges are accepted; deny wins during lookup.
func NewPolicyMap(defaultDeny bool, entries []MapEntry) (*PolicyMap, error) {
	constraints := make([]policyConstraint, 0, len(entries))
	for _, entry := range entries {
		if entry.Verdict != VerdictAllow && entry.Verdict != VerdictDeny {
			return nil, fmt.Errorf("cilium: invalid verdict %d", entry.Verdict)
		}
		if entry.Identity > MaxIdentity {
			return nil, fmt.Errorf("cilium: identity %d exceeds 24 bits", entry.Identity)
		}
		interval, ok := normalizeInterval(entry.Ports)
		if !ok {
			return nil, fmt.Errorf("cilium: invalid port range %s", entry.Ports)
		}
		constraints = append(constraints, policyConstraint{
			identity: entry.Identity,
			protocol: entry.Protocol,
			ports:    []portInterval{interval},
			verdict:  entry.Verdict,
		})
	}
	return compilePolicyMap(defaultDeny, constraints), nil
}

// DefaultDeny reports whether unmatched traffic is denied.
func (policyMap *PolicyMap) DefaultDeny() bool {
	if policyMap == nil {
		return false
	}
	return policyMap.defaultDeny
}

// Entries returns a copy of the compact entries in stable order.
func (policyMap *PolicyMap) Entries() []MapEntry {
	if policyMap == nil {
		return nil
	}
	out := make([]MapEntry, len(policyMap.entries))
	copy(out, policyMap.entries)
	return out
}

// Len returns the number of compact entries.
func (policyMap *PolicyMap) Len() int {
	if policyMap == nil {
		return 0
	}
	return len(policyMap.entries)
}

// Table returns the compact (Identity, Protocol, PortRange) -> verdict
// mapping. The returned map is a copy.
func (policyMap *PolicyMap) Table() map[PolicyMapKey]Verdict {
	if policyMap == nil {
		return nil
	}
	table := make(map[PolicyMapKey]Verdict, len(policyMap.entries))
	for _, entry := range policyMap.entries {
		table[PolicyMapKey{Identity: entry.Identity, Protocol: entry.Protocol, Ports: entry.Ports}] = entry.Verdict
	}
	return table
}

// Lookup evaluates one identity/protocol/port tuple.
func (policyMap *PolicyMap) Lookup(identity Identity, protocol Protocol, port uint16) Verdict {
	verdict, _ := policyMap.LookupWithMatch(identity, protocol, port)
	return verdict
}

// LookupWithMatch is Lookup with an additional flag indicating whether an
// explicit allow or deny entry matched.
func (policyMap *PolicyMap) LookupWithMatch(identity Identity, protocol Protocol, port uint16) (Verdict, bool) {
	if policyMap == nil {
		return VerdictAllow, false
	}
	keys := lookupKeys(identity, protocol)
	portNumber := int(port)

	for _, key := range keys {
		group, ok := policyMap.groups[key]
		if !ok {
			continue
		}
		if intervalContains(group.deny, portNumber) {
			return VerdictDeny, true
		}
	}
	for _, key := range keys {
		group, ok := policyMap.groups[key]
		if !ok {
			continue
		}
		if intervalContains(group.allow, portNumber) {
			return VerdictAllow, true
		}
	}
	if policyMap.defaultDeny {
		return VerdictDeny, false
	}
	return VerdictAllow, false
}

// String renders a compact diagnostic view.
func (policyMap *PolicyMap) String() string {
	if policyMap == nil {
		return "<nil>"
	}
	parts := make([]string, 0, len(policyMap.entries)+1)
	parts = append(parts, fmt.Sprintf("default=%s", ternary(policyMap.defaultDeny, "deny", "allow")))
	for _, entry := range policyMap.entries {
		parts = append(parts, entry.String())
	}
	return strings.Join(parts, " ")
}

func compilePolicyMap(defaultDeny bool, constraints []policyConstraint) *PolicyMap {
	grouped := make(map[groupKey]*verdictRanges)
	for _, constraint := range constraints {
		key := groupKey{identity: constraint.identity, protocol: constraint.protocol}
		group := grouped[key]
		if group == nil {
			group = &verdictRanges{}
			grouped[key] = group
		}
		ports := mergeIntervals(constraint.ports)
		if constraint.verdict == VerdictDeny {
			group.deny = mergeIntervals(append(group.deny, ports...))
		} else {
			group.allow = mergeIntervals(append(group.allow, ports...))
		}
	}

	result := &PolicyMap{
		defaultDeny: defaultDeny,
		groups:      make(map[groupKey]verdictRanges, len(grouped)),
	}

	for key, group := range grouped {
		applicableDeny := make([]portInterval, 0)
		for _, denyKey := range lookupKeys(key.identity, key.protocol) {
			if other, ok := grouped[denyKey]; ok {
				applicableDeny = append(applicableDeny, other.deny...)
			}
		}
		applicableDeny = mergeIntervals(applicableDeny)
		effective := verdictRanges{
			allow: subtractIntervals(mergeIntervals(group.allow), applicableDeny),
			deny:  applicableDeny,
		}

		if len(effective.allow) == 0 && len(effective.deny) == 0 {
			continue
		}
		result.groups[key] = effective
	}
	result.entries = buildEntries(result.groups)
	return result
}

func buildEntries(groups map[groupKey]verdictRanges) []MapEntry {
	entries := make([]MapEntry, 0)
	for key, ranges := range groups {
		for _, interval := range ranges.allow {
			entries = append(entries, MapEntry{
				Identity: key.identity,
				Protocol: key.protocol,
				Ports:    PortRange{Start: uint16(interval.start), End: uint16(interval.end)},
				Verdict:  VerdictAllow,
			})
		}
		for _, interval := range ranges.deny {
			entries = append(entries, MapEntry{
				Identity: key.identity,
				Protocol: key.protocol,
				Ports:    PortRange{Start: uint16(interval.start), End: uint16(interval.end)},
				Verdict:  VerdictDeny,
			})
		}
	}
	sort.Slice(entries, func(i, j int) bool {
		if entries[i].Identity != entries[j].Identity {
			return entries[i].Identity < entries[j].Identity
		}
		if entries[i].Protocol != entries[j].Protocol {
			return entries[i].Protocol < entries[j].Protocol
		}
		if entries[i].Ports.Start != entries[j].Ports.Start {
			return entries[i].Ports.Start < entries[j].Ports.Start
		}
		if entries[i].Ports.End != entries[j].Ports.End {
			return entries[i].Ports.End < entries[j].Ports.End
		}
		return entries[i].Verdict < entries[j].Verdict
	})
	return entries
}

func lookupKeys(identity Identity, protocol Protocol) []groupKey {
	keys := make([]groupKey, 0, 4)
	add := func(key groupKey) {
		for _, existing := range keys {
			if existing == key {
				return
			}
		}
		keys = append(keys, key)
	}
	add(groupKey{identity: identity, protocol: protocol})
	add(groupKey{identity: identity, protocol: ProtocolAny})
	add(groupKey{identity: IdentityAny, protocol: protocol})
	add(groupKey{identity: IdentityAny, protocol: ProtocolAny})
	return keys
}

func normalizeInterval(portRange PortRange) (portInterval, bool) {
	if portRange.Start == 0 && portRange.End == 0 {
		return portInterval{start: 0, end: 65535}, true
	}
	if portRange.End < portRange.Start {
		return portInterval{}, false
	}
	return portInterval{start: int(portRange.Start), end: int(portRange.End)}, true
}

func normalizePortRanges(ranges []PortRange) ([]portInterval, error) {
	if len(ranges) == 0 {
		return []portInterval{{start: 0, end: 65535}}, nil
	}
	out := make([]portInterval, 0, len(ranges))
	for _, portRange := range ranges {
		interval, ok := normalizeInterval(portRange)
		if !ok {
			return nil, fmt.Errorf("cilium: invalid port range %d-%d", portRange.Start, portRange.End)
		}
		out = append(out, interval)
	}
	return mergeIntervals(out), nil
}

func mergeIntervals(intervals []portInterval) []portInterval {
	if len(intervals) == 0 {
		return nil
	}
	work := append([]portInterval(nil), intervals...)
	sort.Slice(work, func(i, j int) bool {
		if work[i].start != work[j].start {
			return work[i].start < work[j].start
		}
		return work[i].end < work[j].end
	})
	out := make([]portInterval, 0, len(work))
	current := work[0]
	for _, interval := range work[1:] {
		if interval.start <= current.end+1 {
			if interval.end > current.end {
				current.end = interval.end
			}
			continue
		}
		out = append(out, current)
		current = interval
	}
	out = append(out, current)
	return out
}

func subtractIntervals(allow, deny []portInterval) []portInterval {
	if len(allow) == 0 {
		return nil
	}
	if len(deny) == 0 {
		return append([]portInterval(nil), allow...)
	}
	out := make([]portInterval, 0, len(allow))
	for _, interval := range allow {
		pieces := []portInterval{interval}
		for _, blocked := range deny {
			if blocked.end < interval.start || blocked.start > interval.end {
				continue
			}
			next := pieces[:0]
			for _, piece := range pieces {
				if blocked.end < piece.start || blocked.start > piece.end {
					next = append(next, piece)
					continue
				}
				if blocked.start > piece.start {
					next = append(next, portInterval{start: piece.start, end: blocked.start - 1})
				}
				if blocked.end < piece.end {
					next = append(next, portInterval{start: blocked.end + 1, end: piece.end})
				}
			}
			pieces = next
			if len(pieces) == 0 {
				break
			}
		}
		out = append(out, pieces...)
	}
	return mergeIntervals(out)
}

func intervalContains(intervals []portInterval, port int) bool {
	index := sort.Search(len(intervals), func(i int) bool {
		return intervals[i].end >= port
	})
	return index < len(intervals) && intervals[index].start <= port
}

func ternary(condition bool, whenTrue, whenFalse string) string {
	if condition {
		return whenTrue
	}
	return whenFalse
}
