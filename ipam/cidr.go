package ipam

import (
	"errors"
	"net"
)

// IPFamily identifies an IP protocol version.
type IPFamily int

const (
	// FamilyUnspecified means the caller does not pin a family.
	FamilyUnspecified IPFamily = 0
	// FamilyIPv4 selects an IPv4 address.
	FamilyIPv4 IPFamily = 4
	// FamilyIPv6 selects an IPv6 address.
	FamilyIPv6 IPFamily = 6
)

// ParseFamily maps an IP to its family. FamilyUnspecified is returned for
// values that are neither a 4-byte nor a 16-byte IP.
func ParseFamily(ip net.IP) IPFamily {
	if ip == nil {
		return FamilyUnspecified
	}
	if v4 := ip.To4(); v4 != nil {
		return FamilyIPv4
	}
	if len(ip) == net.IPv6len {
		return FamilyIPv6
	}
	return FamilyUnspecified
}

// subnet captures the mask-bounded geometry of one CIDR.
type subnet struct {
	family   IPFamily
	ipnet    *net.IPNet
	base     Uint128 // network address as a 128-bit integer
	hostBits uint
	size     Uint128 // number of addresses inside the mask boundary
}

// parseSubnet parses a canonical CIDR and computes its strictly bounded
// 128-bit base address and size. IPv6 subnets spanning the whole 128-bit
// space are rejected because their size cannot be represented without
// overflow.
func parseSubnet(cidr string) (*subnet, error) {
	ip, ipnet, err := net.ParseCIDR(cidr)
	if err != nil {
		return nil, err
	}
	family := ParseFamily(ip)
	if family == FamilyUnspecified || family != ParseFamily(ipnet.IP) {
		return nil, errors.New("ipam: malformed CIDR address family")
	}
	ones, bits := ipnet.Mask.Size()
	hostBits := uint(bits - ones)
	s := &subnet{
		family:   family,
		ipnet:    ipnet,
		hostBits: hostBits,
		base:     ipToU128(ipnet.IP),
	}
	// 1 << hostBits; for hostBits == width this would overflow 128 bits.
	if hostBits >= 128 {
		return nil, errors.New("ipam: subnet spans the entire 128-bit address space")
	}
	s.size = U128From64(1).Lsh(hostBits)
	if s.size.IsZero() {
		return nil, errors.New("ipam: subnet size underflowed to zero")
	}
	return s, nil
}

// contains reports whether the 128-bit offset lies inside the subnet mask.
func (s *subnet) contains(offset Uint128) bool {
	return offset.Cmp(s.size) < 0
}

// offsetOf maps an absolute IP to its zero-based offset from the network
// address. It rejects foreign address families and mask boundary overflow.
func (s *subnet) offsetOf(ip net.IP) (Uint128, error) {
	if ParseFamily(ip) != s.family {
		return Uint128{}, errors.New("ipam: IP address family does not match subnet")
	}
	absolute := ipToU128(ip)
	offset, underflow := absolute.Sub(s.base)
	if underflow || !s.contains(offset) {
		return Uint128{}, ErrOutOfRange
	}
	return offset, nil
}

// ipAt renders the address at a zero-based offset, rejecting any value
// that crosses the subnet mask boundary.
func (s *subnet) ipAt(offset Uint128) (net.IP, error) {
	if !s.contains(offset) {
		return nil, ErrOutOfRange
	}
	absolute, overflow := s.base.Add(offset)
	if overflow {
		return nil, errors.New("ipam: address computation overflowed 128 bits")
	}
	return u128ToIP(absolute, s.family), nil
}

// broadcastOffset returns the offset of the directed broadcast address
// for IPv4 subnets. IPv6 has no broadcast concept.
func (s *subnet) broadcastOffset() (Uint128, bool) {
	if s.family != FamilyIPv4 || s.hostBits == 0 {
		return Uint128{}, false
	}
	offset, underflow := s.size.Sub(U128From64(1))
	return offset, !underflow
}

// ipToU128 maps an IPv4 (4 or 16 bytes) or IPv6 address to a 128-bit
// integer using its canonical wire bytes.
func ipToU128(ip net.IP) Uint128 {
	return U128FromBytes(canonical16(ip))
}

// canonical16 always yields the 16-byte numeric representation so an IPv4
// address has the same integer value whether it arrived as 4 or 16 bytes.
func canonical16(ip net.IP) []byte {
	if v4 := ip.To4(); v4 != nil {
		var padded [16]byte
		copy(padded[12:], v4)
		return padded[:]
	}
	return ip.To16()
}

// u128ToIP renders a 128-bit integer in the requested family. IPv4 values
// return the canonical 4-byte form.
func u128ToIP(u Uint128, family IPFamily) net.IP {
	raw := u.ToBytes()
	if family == FamilyIPv4 {
		return net.IP(raw[12:16]).To4()
	}
	return net.IP(raw[:]).To16()
}

// canonicalIP returns the family-canonical byte form used as a map key.
func canonicalIP(ip net.IP) net.IP {
	if v4 := ip.To4(); v4 != nil {
		return v4
	}
	return ip.To16()
}

// sameIP compares two addresses in their canonical family form.
func sameIP(a, b net.IP) bool {
	ca, cb := canonicalIP(a), canonicalIP(b)
	if len(ca) != len(cb) {
		return false
	}
	for i := range ca {
		if ca[i] != cb[i] {
			return false
		}
	}
	return true
}
