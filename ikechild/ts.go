package ikechild

import (
	"encoding/binary"
	"fmt"
	"net"
	"sort"
)

// TSType is the traffic selector address family, matching the IKEv2 TS payload
// type values (RFC 7296 section 3.6).
type TSType uint8

const (
	// TSTypeIPv4 is an IPv4 address range (TS type 7 in RFC 7296? the IKEv2
	// TS type codes are 1 for IPv4 and 2 for IPv6 in the selector payload).
	TSTypeIPv4 TSType = 1
	// TSTypeIPv6 is an IPv6 address range.
	TSTypeIPv6 TSType = 2
)

// TrafficSelector is a single IKEv2 traffic selector: an IP protocol plus an
// inclusive source/destination address range and an inclusive port range.
//
// Protocol 0 means "any protocol" and port range [0, 65535] means any port.
// Addresses are stored normalized (16-byte form); use the constructors.
type TrafficSelector struct {
	Type      TSType
	Protocol  uint8
	StartPort uint16
	EndPort   uint16
	StartIP   net.IP
	EndIP     net.IP
}

// NewIPv4TS builds an IPv4 traffic selector from dotted-quad address strings.
func NewIPv4TS(protocol uint8, startAddr, endAddr string, startPort, endPort uint16) (TrafficSelector, error) {
	start := net.ParseIP(startAddr).To4()
	end := net.ParseIP(endAddr).To4()
	if start == nil || end == nil {
		return TrafficSelector{}, fmt.Errorf("ikechild: invalid IPv4 range %q-%q", startAddr, endAddr)
	}
	if cmpIP4(start, end) > 0 {
		start, end = end, start
	}
	if startPort > endPort {
		startPort, endPort = endPort, startPort
	}
	return TrafficSelector{
		Type:      TSTypeIPv4,
		Protocol:  protocol,
		StartPort: startPort,
		EndPort:   endPort,
		StartIP:   append(net.IP(nil), start...),
		EndIP:     append(net.IP(nil), end...),
	}, nil
}

// MustIPv4TS is NewIPv4TS that panics on error, intended for static test and
// configuration data.
func MustIPv4TS(protocol uint8, startAddr, endAddr string, startPort, endPort uint16) TrafficSelector {
	ts, err := NewIPv4TS(protocol, startAddr, endAddr, startPort, endPort)
	if err != nil {
		panic(err)
	}
	return ts
}

// NewIPv6TS builds an IPv6 traffic selector from textual addresses.
func NewIPv6TS(protocol uint8, startAddr, endAddr string, startPort, endPort uint16) (TrafficSelector, error) {
	start := net.ParseIP(startAddr).To16()
	end := net.ParseIP(endAddr).To16()
	if start == nil || end == nil {
		return TrafficSelector{}, fmt.Errorf("ikechild: invalid IPv6 range %q-%q", startAddr, endAddr)
	}
	if cmpIP16(start, end) > 0 {
		start, end = end, start
	}
	if startPort > endPort {
		startPort, endPort = endPort, startPort
	}
	return TrafficSelector{
		Type:      TSTypeIPv6,
		Protocol:  protocol,
		StartPort: startPort,
		EndPort:   endPort,
		StartIP:   append(net.IP(nil), start...),
		EndIP:     append(net.IP(nil), end...),
	}, nil
}

// MustIPv6TS is NewIPv6TS that panics on error, intended for static test and
// configuration data.
func MustIPv6TS(protocol uint8, startAddr, endAddr string, startPort, endPort uint16) TrafficSelector {
	ts, err := NewIPv6TS(protocol, startAddr, endAddr, startPort, endPort)
	if err != nil {
		panic(err)
	}
	return ts
}

// AnyIPv4 returns the wildcard IPv4 selector (all addresses, protocols and
// ports).
func AnyIPv4() TrafficSelector {
	return TrafficSelector{
		Type:      TSTypeIPv4,
		Protocol:  0,
		StartPort: 0,
		EndPort:   65535,
		StartIP:   net.IPv4(0, 0, 0, 0),
		EndIP:     net.IPv4(255, 255, 255, 255),
	}
}

// Family reports the address family, inferring it from StartIP when Type is
// unset.
func (t TrafficSelector) Family() TSType {
	if t.Type == TSTypeIPv4 || t.Type == TSTypeIPv6 {
		return t.Type
	}
	if t.StartIP != nil && t.StartIP.To4() != nil {
		return TSTypeIPv4
	}
	return TSTypeIPv6
}

// String renders the selector for logs and test output.
func (t TrafficSelector) String() string {
	return fmt.Sprintf("TS(%s proto=%d ports=%d-%d)", ipRangeString(t.StartIP, t.EndIP), t.Protocol, t.StartPort, t.EndPort)
}

func ipRangeString(start, end net.IP) string {
	if start == nil || end == nil {
		return "<nil>"
	}
	if start.Equal(end) {
		return start.String()
	}
	return start.String() + "-" + end.String()
}

func cmpIP4(a, b net.IP) int {
	return cmpBytes(a.To4(), b.To4())
}

func cmpIP16(a, b net.IP) int {
	return cmpBytes(a.To16(), b.To16())
}

func cmpBytes(a, b []byte) int {
	for i := 0; i < len(a) && i < len(b); i++ {
		if a[i] != b[i] {
			if a[i] < b[i] {
				return -1
			}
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

func maxIP(a, b net.IP) net.IP {
	if cmpIP16(a, b) >= 0 {
		return a
	}
	return b
}

func minIP(a, b net.IP) net.IP {
	if cmpIP16(a, b) <= 0 {
		return a
	}
	return b
}

// IntersectTS returns the intersection of two traffic selectors. The boolean
// is false when the selectors have no common protocol, address family/range or
// port range. A protocol value of 0 acts as a wildcard.
func IntersectTS(a, b TrafficSelector) (TrafficSelector, bool) {
	if a.Family() != b.Family() {
		return TrafficSelector{}, false
	}

	protocol := a.Protocol
	switch {
	case a.Protocol == 0:
		protocol = b.Protocol
	case b.Protocol == 0:
		protocol = a.Protocol
	case a.Protocol != b.Protocol:
		return TrafficSelector{}, false
	}

	startIP := maxIP(a.StartIP.To16(), b.StartIP.To16())
	endIP := minIP(a.EndIP.To16(), b.EndIP.To16())
	if cmpIP16(startIP, endIP) > 0 {
		return TrafficSelector{}, false
	}

	startPort := maxU16(a.StartPort, b.StartPort)
	endPort := minU16(a.EndPort, b.EndPort)
	if startPort > endPort {
		return TrafficSelector{}, false
	}

	family := a.Family()
	if family == TSTypeIPv4 {
		startIP = net.IP(startIP.To4())
		endIP = net.IP(endIP.To4())
	}
	return TrafficSelector{
		Type:      family,
		Protocol:  protocol,
		StartPort: startPort,
		EndPort:   endPort,
		StartIP:   append(net.IP(nil), startIP...),
		EndIP:     append(net.IP(nil), endIP...),
	}, true
}

func maxU16(a, b uint16) uint16 {
	if a > b {
		return a
	}
	return b
}

func minU16(a, b uint16) uint16 {
	if a < b {
		return a
	}
	return b
}

// NarrowSelectors intersects every proposed selector with every allowed policy
// selector and returns the deduplicated narrowed set.
//
// When policy is empty the proposed set is returned unchanged: a gateway with
// no configured selector policy accepts the proposal as-is. When no pair
// intersects the result is nil; the caller must reject the negotiation rather
// than install an empty selector set.
func NarrowSelectors(proposed, policy []TrafficSelector) []TrafficSelector {
	if len(policy) == 0 {
		return cloneTSList(proposed)
	}
	var narrowed []TrafficSelector
	seen := make(map[string]struct{})
	for _, p := range proposed {
		for _, allowed := range policy {
			intersection, ok := IntersectTS(p, allowed)
			if !ok {
				continue
			}
			key := tsKey(intersection)
			if _, dup := seen[key]; dup {
				continue
			}
			seen[key] = struct{}{}
			narrowed = append(narrowed, intersection)
		}
	}
	sort.SliceStable(narrowed, func(i, j int) bool { return tsKey(narrowed[i]) < tsKey(narrowed[j]) })
	return narrowed
}

func cloneTSList(in []TrafficSelector) []TrafficSelector {
	if in == nil {
		return nil
	}
	out := make([]TrafficSelector, len(in))
	for i, ts := range in {
		out[i] = cloneTS(ts)
	}
	return out
}

func cloneTS(ts TrafficSelector) TrafficSelector {
	ts.StartIP = append(net.IP(nil), ts.StartIP...)
	ts.EndIP = append(net.IP(nil), ts.EndIP...)
	return ts
}

func tsKey(ts TrafficSelector) string {
	var buf [4 + 2 + 2 + 16 + 16]byte
	binary.BigEndian.PutUint16(buf[0:2], uint16(ts.Type))
	buf[2] = ts.Protocol
	binary.BigEndian.PutUint16(buf[3:5], ts.StartPort)
	binary.BigEndian.PutUint16(buf[5:7], ts.EndPort)
	start := ts.StartIP.To16()
	end := ts.EndIP.To16()
	copy(buf[7:23], start)
	copy(buf[23:39], end)
	return string(buf[:])
}
