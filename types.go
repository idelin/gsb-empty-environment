package evpn

import (
	"encoding/binary"
	"encoding/hex"
	"errors"
	"fmt"
	"net"
	"net/netip"
	"strconv"
	"strings"
)

// Sentinel errors returned by the package. Callers may use errors.Is to test
// for a category of failure while retaining the detailed error text.
var (
	ErrInvalidRoute         = errors.New("evpn: invalid route")
	ErrInvalidMAC           = errors.New("evpn: invalid MAC address")
	ErrInvalidESI           = errors.New("evpn: invalid ESI")
	ErrInvalidRD            = errors.New("evpn: invalid route distinguisher")
	ErrMalformedNLRI        = errors.New("evpn: malformed NLRI")
	ErrMalformedUpdate      = errors.New("evpn: malformed BGP UPDATE")
	ErrUnsupportedRouteType = errors.New("evpn: unsupported EVPN route type")
	ErrNoDFCandidates       = errors.New("evpn: no DF candidates")
	ErrMACFrozen            = errors.New("evpn: MAC is frozen")
)

// MAC is a 48-bit IEEE 802 MAC address. It is an array so that it can be used
// as a map key without allocation.
type MAC [6]byte

// MACAddr is an alias kept for callers that prefer a more explicit name.
type MACAddr = MAC

// ParseMAC parses a MAC address in any format accepted by net.ParseMAC
// (aa:bb:cc:dd:ee:ff, aa-bb-cc-dd-ee-ff, aabb.ccdd.eeff) as well as an
// unseparated 12-digit hex string.
func ParseMAC(s string) (MAC, error) {
	s = strings.TrimSpace(s)
	if s == "" {
		return MAC{}, fmt.Errorf("%w: empty string", ErrInvalidMAC)
	}
	if len(s) == 12 && !strings.ContainsAny(s, ":-.") {
		var out MAC
		b, err := hex.DecodeString(s)
		if err != nil {
			return MAC{}, fmt.Errorf("%w: %q: %v", ErrInvalidMAC, s, err)
		}
		copy(out[:], b)
		return out, nil
	}
	hw, err := net.ParseMAC(s)
	if err != nil {
		return MAC{}, fmt.Errorf("%w: %q: %v", ErrInvalidMAC, s, err)
	}
	return MACFromHardwareAddr(hw)
}

// MustParseMAC is ParseMAC for use in tests and static configuration.
func MustParseMAC(s string) MAC {
	m, err := ParseMAC(s)
	if err != nil {
		panic(err)
	}
	return m
}

// MACFromHardwareAddr converts a net.HardwareAddr of length 6 to a MAC.
func MACFromHardwareAddr(hw net.HardwareAddr) (MAC, error) {
	if len(hw) != 6 {
		return MAC{}, fmt.Errorf("%w: length %d", ErrInvalidMAC, len(hw))
	}
	var m MAC
	copy(m[:], hw)
	return m, nil
}

// MACFromBytes converts a 6-byte slice to a MAC.
func MACFromBytes(b []byte) (MAC, error) {
	if len(b) != 6 {
		return MAC{}, fmt.Errorf("%w: length %d", ErrInvalidMAC, len(b))
	}
	var m MAC
	copy(m[:], b)
	return m, nil
}

func (m MAC) String() string {
	return fmt.Sprintf("%02x:%02x:%02x:%02x:%02x:%02x", m[0], m[1], m[2], m[3], m[4], m[5])
}

func (m MAC) HardwareAddr() net.HardwareAddr {
	hw := make(net.HardwareAddr, 6)
	copy(hw, m[:])
	return hw
}

func (m MAC) IsZero() bool { return m == MAC{} }

// IsMulticast reports whether the group bit is set.
func (m MAC) IsMulticast() bool { return m[0]&0x01 != 0 }

func (m MAC) MarshalText() ([]byte, error) { return []byte(m.String()), nil }

func (m *MAC) UnmarshalText(text []byte) error {
	parsed, err := ParseMAC(string(text))
	if err != nil {
		return err
	}
	*m = parsed
	return nil
}

// ESI is an RFC 7432 Ethernet Segment Identifier (10 octets).
type ESI [10]byte

// EthernetSegmentID is an alias for ESI.
type EthernetSegmentID = ESI

// ParseESI parses a 10-byte ESI from a colon, dash, dot, or whitespace
// separated hex string, a bare hex string, or the decimal/hex value "0".
// The value is left-padded so that, for example, "100" means the ten-byte
// big-endian value 0x000000000000000100.
func ParseESI(s string) (ESI, error) {
	var out ESI
	s = strings.TrimSpace(s)
	if s == "" || s == "0" {
		return out, nil
	}
	raw := strings.ToLower(s)
	raw = strings.TrimPrefix(raw, "0x")
	raw = strings.NewReplacer(":", "", "-", "", ".", "", " ", "", "_", "").Replace(raw)
	if len(raw) > 20 {
		return ESI{}, fmt.Errorf("%w: %q is longer than 10 bytes", ErrInvalidESI, s)
	}
	if len(raw)%2 == 1 {
		raw = "0" + raw
	}
	b, err := hex.DecodeString(raw)
	if err != nil {
		return ESI{}, fmt.Errorf("%w: %q: %v", ErrInvalidESI, s, err)
	}
	copy(out[len(out)-len(b):], b)
	return out, nil
}

// MustParseESI is ParseESI for static configuration.
func MustParseESI(s string) ESI {
	e, err := ParseESI(s)
	if err != nil {
		panic(err)
	}
	return e
}

// ESIFromMAC builds the RFC 7432 MAC-based ESI (type 3) for mac.
func ESIFromMAC(mac MAC) ESI {
	var out ESI
	out[0] = 3
	copy(out[1:7], mac[:])
	return out
}

func (e ESI) String() string {
	const digits = "0123456789abcdef"
	buf := make([]byte, 0, len(e)*3-1)
	for i, b := range e {
		if i != 0 {
			buf = append(buf, ':')
		}
		buf = append(buf, digits[b>>4], digits[b&0x0f])
	}
	return string(buf)
}

func (e ESI) IsZero() bool { return e == ESI{} }

func (e ESI) MarshalText() ([]byte, error) { return []byte(e.String()), nil }

func (e *ESI) UnmarshalText(text []byte) error {
	parsed, err := ParseESI(string(text))
	if err != nil {
		return err
	}
	*e = parsed
	return nil
}

// RD is an 8-byte BGP route distinguisher.
type RD [8]byte

// RouteDistinguisher is an alias for RD.
type RouteDistinguisher = RD

// NewRD creates a route distinguisher. Two-byte ASNs use type 0 and
// four-byte ASNs use type 2. The assigned value is truncated only when it
// does not fit the selected encoding; callers that need strict validation
// should use ParseRD or check the result with Valid.
func NewRD(asn, assigned uint32) RD {
	var rd RD
	if asn <= 0xffff {
		binary.BigEndian.PutUint16(rd[0:2], 0)
		binary.BigEndian.PutUint16(rd[2:4], uint16(asn))
		binary.BigEndian.PutUint32(rd[4:8], assigned)
		return rd
	}
	binary.BigEndian.PutUint16(rd[0:2], 2)
	binary.BigEndian.PutUint32(rd[2:6], asn)
	binary.BigEndian.PutUint16(rd[6:8], uint16(assigned))
	return rd
}

// NewRDIPv4 creates an IPv4 administrator-field route distinguisher (type 1).
func NewRDIPv4(ip netip.Addr, assigned uint16) RD {
	var rd RD
	ip = normalizeAddr(ip)
	binary.BigEndian.PutUint16(rd[0:2], 1)
	if ip.Is4() {
		v4 := ip.As4()
		copy(rd[2:6], v4[:])
	}
	binary.BigEndian.PutUint16(rd[6:8], assigned)
	return rd
}

// ParseRD parses "asn:value" or "ipv4:value" into an RD. "0" denotes the
// all-zero RD.
func ParseRD(s string) (RD, error) {
	var rd RD
	s = strings.TrimSpace(s)
	if s == "" || s == "0" {
		return rd, nil
	}
	idx := strings.LastIndexByte(s, ':')
	if idx <= 0 || idx == len(s)-1 {
		return RD{}, fmt.Errorf("%w: %q", ErrInvalidRD, s)
	}
	admin, assignedStr := s[:idx], s[idx+1:]
	assigned, err := strconv.ParseUint(assignedStr, 10, 32)
	if err != nil {
		return RD{}, fmt.Errorf("%w: %q: %v", ErrInvalidRD, s, err)
	}
	if ip, err := netip.ParseAddr(strings.Trim(admin, "[]")); err == nil {
		ip = normalizeAddr(ip)
		if !ip.Is4() || assigned > 0xffff {
			return RD{}, fmt.Errorf("%w: %q", ErrInvalidRD, s)
		}
		return NewRDIPv4(ip, uint16(assigned)), nil
	}
	asn, err := strconv.ParseUint(admin, 10, 32)
	if err != nil {
		return RD{}, fmt.Errorf("%w: %q: %v", ErrInvalidRD, s, err)
	}
	if asn <= 0xffff {
		if assigned > 0xffffffff {
			return RD{}, fmt.Errorf("%w: %q", ErrInvalidRD, s)
		}
		return NewRD(uint32(asn), uint32(assigned)), nil
	}
	if assigned > 0xffff {
		return RD{}, fmt.Errorf("%w: %q", ErrInvalidRD, s)
	}
	return NewRD(uint32(asn), uint32(assigned)), nil
}

// MustParseRD is ParseRD for static configuration.
func MustParseRD(s string) RD {
	rd, err := ParseRD(s)
	if err != nil {
		panic(err)
	}
	return rd
}

func (rd RD) String() string {
	switch binary.BigEndian.Uint16(rd[0:2]) {
	case 0:
		return fmt.Sprintf("%d:%d", binary.BigEndian.Uint16(rd[2:4]), binary.BigEndian.Uint32(rd[4:8]))
	case 1:
		ip := netip.AddrFrom4([4]byte{rd[2], rd[3], rd[4], rd[5]})
		return fmt.Sprintf("%s:%d", ip, binary.BigEndian.Uint16(rd[6:8]))
	case 2:
		return fmt.Sprintf("%d:%d", binary.BigEndian.Uint32(rd[2:6]), binary.BigEndian.Uint16(rd[6:8]))
	default:
		return "0x" + hex.EncodeToString(rd[:])
	}
}

func (rd RD) MarshalText() ([]byte, error) { return []byte(rd.String()), nil }

func (rd *RD) UnmarshalText(text []byte) error {
	parsed, err := ParseRD(string(text))
	if err != nil {
		return err
	}
	*rd = parsed
	return nil
}

// MACMobility is the RFC 7432 MAC Mobility extended community. Present
// distinguishes a sequence number of zero that was advertised explicitly
// from a route that carried no mobility community.
type MACMobility struct {
	Sticky  bool   `json:"sticky"`
	Seq     uint32 `json:"seq"`
	Present bool   `json:"present"`
}

// MACMobilityExtendedCommunity is an alias for MACMobility.
type MACMobilityExtendedCommunity = MACMobility

// NewMACMobility creates a present MAC mobility community.
func NewMACMobility(seq uint32, sticky bool) MACMobility {
	return MACMobility{Sticky: sticky, Seq: seq, Present: true}
}

// Sequence returns the mobility sequence number.
func (m MACMobility) Sequence() uint32 { return m.Seq }

func (m MACMobility) String() string {
	if !m.Present && !m.Sticky && m.Seq == 0 {
		return "none"
	}
	flags := ""
	if m.Sticky {
		flags = ",sticky"
	}
	return fmt.Sprintf("seq=%d%s", m.Seq, flags)
}

// MACKey identifies a layer-2 forwarding entry. VLAN is the EVPN Ethernet
// Tag ID (EVI/VLAN).
type MACKey struct {
	VLAN uint32 `json:"vlan"`
	MAC  MAC    `json:"mac"`
}

func (k MACKey) String() string {
	return fmt.Sprintf("%d/%s", k.VLAN, k.MAC)
}

// normalizeAddr removes IPv4-mapped IPv6 representation and transport zones
// so that addresses compare consistently as map keys.
func normalizeAddr(a netip.Addr) netip.Addr {
	if !a.IsValid() {
		return netip.Addr{}
	}
	if a.Is4In6() {
		a = a.Unmap()
	}
	if a.Zone() != "" {
		a = a.WithZone("")
	}
	return a
}

// ParseIP parses an address and normalizes IPv4-mapped IPv6 forms.
func ParseIP(s string) (netip.Addr, error) {
	s = strings.TrimSpace(s)
	s = strings.TrimPrefix(s, "[")
	s = strings.TrimSuffix(s, "]")
	a, err := netip.ParseAddr(s)
	if err != nil {
		return netip.Addr{}, fmt.Errorf("evpn: invalid IP %q: %w", s, err)
	}
	return normalizeAddr(a), nil
}

// MustParseIP is ParseIP for static configuration.
func MustParseIP(s string) netip.Addr {
	a, err := ParseIP(s)
	if err != nil {
		panic(err)
	}
	return a
}

// AddrFromIP converts net.IP to a normalized netip.Addr.
func AddrFromIP(ip net.IP) (netip.Addr, bool) {
	a, ok := netip.AddrFromSlice(ip)
	if !ok {
		return netip.Addr{}, false
	}
	return normalizeAddr(a), true
}

// PrefixOf returns a normalized, masked prefix.
func PrefixOf(p netip.Prefix) netip.Prefix {
	if !p.IsValid() {
		return netip.Prefix{}
	}
	addr, bits := p.Addr(), p.Bits()
	if addr.Is4In6() && bits >= 96 {
		addr = addr.Unmap()
		bits -= 96
	} else if addr.Zone() != "" {
		addr = addr.WithZone("")
	}
	return netip.PrefixFrom(addr, bits).Masked()
}
