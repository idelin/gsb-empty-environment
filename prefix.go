package bgpsec

import (
	"fmt"
	"net"
	"strings"
)

// Address family identifiers (RFC 4760 / IANA Address Family Numbers).
const (
	AFIIPv4 uint16 = 1
	AFIIPv6 uint16 = 2

	// SAFIUnicast is the Subsequent Address Family Identifier for unicast.
	SAFIUnicast uint8 = 1
)

// Prefix is a single BGP NLRI prefix in its wire encoding family.
//
// Addr holds ceil(Bits/8) address octets in network order; any trailing
// (unused) bits of the last octet are zero.
type Prefix struct {
	AFI  uint16
	SAFI uint8
	Bits int
	Addr []byte
}

// AddressLen returns the full address width in octets (4 for IPv4, 16 IPv6).
func (p Prefix) AddressLen() int {
	if p.AFI == AFIIPv6 {
		return net.IPv6len
	}
	return net.IPv4len
}

// EncodedLen returns the number of address octets carried on the wire.
func (p Prefix) EncodedLen() int { return (p.Bits + 7) / 8 }

// Encoding returns the BGP NLRI prefix encoding: one octet of prefix length
// in bits followed by ceil(Bits/8) prefix octets.
func (p Prefix) Encoding() []byte {
	addr := p.addrBytes()
	out := make([]byte, 0, 1+len(addr))
	out = append(out, byte(p.Bits))
	out = append(out, addr...)
	return out
}

func (p Prefix) addrBytes() []byte {
	n := p.EncodedLen()
	if len(p.Addr) == n {
		return p.Addr
	}
	out := make([]byte, n)
	copy(out, p.Addr)
	return out
}

// IP returns the full-width (4 or 16 octet) IP address with the prefix bytes
// placed at the leading positions.
func (p Prefix) IP() net.IP {
	full := make(net.IP, p.AddressLen())
	copy(full, p.addrBytes())
	return full
}

// Network returns the *net.IPNet corresponding to the prefix.
func (p Prefix) Network() *net.IPNet {
	ip := p.IP()
	if p.AFI == AFIIPv4 {
		return &net.IPNet{IP: ip.To4(), Mask: net.CIDRMask(p.Bits, net.IPv4len*8)}
	}
	return &net.IPNet{IP: ip, Mask: net.CIDRMask(p.Bits, net.IPv6len*8)}
}

// String renders the prefix in CIDR notation, e.g. 192.0.2.0/24.
func (p Prefix) String() string {
	ip := p.IP()
	if p.AFI == AFIIPv4 {
		return fmt.Sprintf("%s/%d", ip.To4().String(), p.Bits)
	}
	return fmt.Sprintf("%s/%d", ip.String(), p.Bits)
}

// Contains reports whether p is a prefix of q (same AFI, p no longer than q,
// and the leading p.Bits address bits match).
func (p Prefix) Contains(q Prefix) bool {
	if p.AFI != q.AFI || p.Bits > q.Bits {
		return false
	}
	pb := p.addrBytes()
	qb := q.addrBytes()
	fullBytes := p.Bits / 8
	for i := 0; i < fullBytes; i++ {
		if pb[i] != qb[i] {
			return false
		}
	}
	if rem := p.Bits % 8; rem != 0 {
		mask := byte(0xFF << (8 - rem))
		if pb[fullBytes]&mask != qb[fullBytes]&mask {
			return false
		}
	}
	return true
}

// ParsePrefixString parses a CIDR string such as "192.0.2.0/24" or
// "2001:db8::/32" into a Prefix with AFI/SAFI set for unicast.
func ParsePrefixString(s string) (Prefix, error) {
	s = strings.TrimSpace(s)
	ip, network, err := net.ParseCIDR(s)
	if err != nil {
		return Prefix{}, fmt.Errorf("bgpsec: invalid prefix %q: %w", s, err)
	}
	ones, _ := network.Mask.Size()
	afi := AFIIPv4
	addr := ip.To4()
	if addr == nil {
		afi = AFIIPv6
		addr = ip.To16()
	}
	encLen := (ones + 7) / 8
	raw := make([]byte, encLen)
	copy(raw, addr[:encLen])
	if rem := ones % 8; rem != 0 {
		raw[encLen-1] &= byte(0xFF << (8 - rem))
	}
	return Prefix{AFI: afi, SAFI: SAFIUnicast, Bits: ones, Addr: raw}, nil
}

// parsePrefixes decodes a stream of BGP NLRI prefixes. Each prefix is a length
// octet (bits) followed by ceil(bits/8) address octets. Trailing unused bits
// are normalized to zero.
func parsePrefixes(afi uint16, safi uint8, nlri []byte) ([]Prefix, error) {
	maxBits := net.IPv4len * 8
	if afi == AFIIPv6 {
		maxBits = net.IPv6len * 8
	}
	var out []Prefix
	for len(nlri) > 0 {
		bits := int(nlri[0])
		nlri = nlri[1:]
		if bits > maxBits {
			return nil, rejectf(CodeParseUpdate, "NLRI prefix length %d exceeds AFI %d maximum %d", bits, afi, maxBits)
		}
		addrLen := (bits + 7) / 8
		if len(nlri) < addrLen {
			return nil, rejectf(CodeParseUpdate, "truncated NLRI prefix: need %d address octets, have %d", addrLen, len(nlri))
		}
		addr := append([]byte(nil), nlri[:addrLen]...)
		nlri = nlri[addrLen:]
		if rem := bits % 8; rem != 0 && addrLen > 0 {
			addr[addrLen-1] &= byte(0xFF << (8 - rem))
		}
		out = append(out, Prefix{AFI: afi, SAFI: safi, Bits: bits, Addr: addr})
	}
	return out, nil
}

// encodePrefixes concatenates the wire encodings of prefixes.
func encodePrefixes(prefixes []Prefix) []byte {
	var out []byte
	for _, p := range prefixes {
		out = append(out, p.Encoding()...)
	}
	return out
}
