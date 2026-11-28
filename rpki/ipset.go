package rpki

import (
	"crypto/x509"
	"encoding/asn1"
	"errors"
	"math/big"
	"net"
)

// ErrUnknownIPFamily is returned when an AFI is neither IPv4 nor IPv6.
var ErrUnknownIPFamily = errors.New("rpki: unknown IP address family")

// ipRange is an inclusive [start, end] interval of host addresses, stored as
// fixed-width big integers (32 bits for IPv4, 128 bits for IPv6).
type ipRange struct {
	start *big.Int
	end   *big.Int
}

// IPSet is a union of non-overlapping, normalized address intervals for one
// address family. It models the authorization space conveyed by the RFC 3779
// id-pe-ipAddrBlocks extension.
type IPSet struct {
	AFI    uint16
	ranges []ipRange
}

// NewIPSet creates an empty set for AFIIPv4 or AFIIPv6.
func NewIPSet(afi uint16) *IPSet {
	if afi != AFIIPv4 && afi != AFIIPv6 {
		return nil
	}
	return &IPSet{AFI: afi}
}

// fullRange returns [0, 2^bits-1].
func fullRange(bits uint) ipRange {
	one := big.NewInt(1)
	return ipRange{
		start: big.NewInt(0),
		end:   new(big.Int).Sub(new(big.Int).Lsh(one, bits), one),
	}
}

func familyBits(afi uint16) (uint, error) {
	switch afi {
	case AFIIPv4:
		return 32, nil
	case AFIIPv6:
		return 128, nil
	default:
		return 0, ErrUnknownIPFamily
	}
}

// AddPrefix inserts the prefix prefixLength/prefixLength into the set.
func (s *IPSet) AddPrefix(prefixBytes []byte, prefixLength int) error {
	bits, err := familyBits(s.AFI)
	if err != nil {
		return err
	}
	if prefixLength < 0 || uint(prefixLength) > bits {
		return errors.New("rpki: prefix length outside address family bounds")
	}
	addr, err := padToWidth(prefixBytes, bits)
	if err != nil {
		return err
	}
	hostBits := bits - uint(prefixLength)
	start := new(big.Int).Rsh(new(big.Int).SetBytes(addr), hostBits)
	start.Lsh(start, hostBits)
	if hostBits == 0 {
		s.addRange(ipRange{start: new(big.Int).Set(start), end: new(big.Int).Set(start)})
		return nil
	}
	size := new(big.Int).Lsh(big.NewInt(1), hostBits)
	end := new(big.Int).Add(start, size)
	end.Sub(end, big.NewInt(1))
	s.addRange(ipRange{start: start, end: end})
	return nil
}

// AddRange inserts an inclusive [start, end] interval of full-width addresses.
func (s *IPSet) AddRange(start, end net.IP) error {
	bits, err := familyBits(s.AFI)
	if err != nil {
		return err
	}
	startBytes, err := padToWidth(start, bits)
	if err != nil {
		return err
	}
	endBytes, err := padToWidth(end, bits)
	if err != nil {
		return err
	}
	lo := new(big.Int).SetBytes(startBytes)
	hi := new(big.Int).SetBytes(endBytes)
	if lo.Cmp(hi) > 0 {
		return errors.New("rpki: inverted IP range")
	}
	s.addRange(ipRange{start: lo, end: hi})
	return nil
}

func (s *IPSet) addRange(r ipRange) {
	s.ranges = append(s.ranges, r)
	s.normalize()
}

// normalize merges overlapping or adjacent intervals and keeps them sorted.
func (s *IPSet) normalize() {
	if len(s.ranges) < 2 {
		return
	}
	for i := 1; i < len(s.ranges); i++ {
		for j := i; j > 0 && s.ranges[j-1].start.Cmp(s.ranges[j].start) > 0; j-- {
			s.ranges[j-1], s.ranges[j] = s.ranges[j], s.ranges[j-1]
		}
	}
	merged := s.ranges[:0]
	for _, r := range s.ranges {
		if len(merged) == 0 {
			merged = append(merged, r)
			continue
		}
		last := &merged[len(merged)-1]
		adjacent := new(big.Int).Add(last.end, big.NewInt(1))
		if r.start.Cmp(adjacent) <= 0 {
			if r.end.Cmp(last.end) > 0 {
				last.end = r.end
			}
			continue
		}
		merged = append(merged, r)
	}
	s.ranges = merged
}

// Ranges returns a copy of the normalized intervals in ascending order.
func (s *IPSet) Ranges() []struct{ Start, End net.IP } {
	bits, _ := familyBits(s.AFI)
	out := make([]struct{ Start, End net.IP }, 0, len(s.ranges))
	for _, r := range s.ranges {
		out = append(out, struct{ Start, End net.IP }{
			Start: intToIP(r.start, bits),
			End:   intToIP(r.end, bits),
		})
	}
	return out
}

// Empty reports whether no address is authorized.
func (s *IPSet) Empty() bool { return len(s.ranges) == 0 }

func (s *IPSet) contains(value *big.Int) bool {
	for _, r := range s.ranges {
		if value.Cmp(r.start) >= 0 && value.Cmp(r.end) <= 0 {
			return true
		}
	}
	return false
}

// SubsetOf reports whether every address in s is also in other. This is the
// RFC 3779 containment relation (equality is a subset) used by RFC 6482/9582
// ROA validation.
func (s *IPSet) SubsetOf(other *IPSet) bool {
	if s == nil || other == nil || s.AFI != other.AFI {
		return false
	}
	for _, r := range s.ranges {
		if !other.contains(r.start) || !other.contains(r.end) {
			return false
		}
	}
	return true
}

// ProperSubsetOf reports SubsetOf plus strict inequality: other must authorize
// at least one address that s does not. Policies that demand a strict
// inheritance chain can use this instead of SubsetOf.
func (s *IPSet) ProperSubsetOf(other *IPSet) bool {
	if !s.SubsetOf(other) {
		return false
	}
	for _, r := range other.ranges {
		if !s.contains(r.start) || !s.contains(r.end) {
			return true
		}
	}
	return false
}

// Equal reports whether both sets authorize exactly the same address space.
func (s *IPSet) Equal(other *IPSet) bool {
	return s.SubsetOf(other) && other.SubsetOf(s)
}

func padToWidth(b []byte, bits uint) ([]byte, error) {
	width := int(bits / 8)
	if len(b) > width {
		return nil, errors.New("rpki: address value wider than family width")
	}
	out := make([]byte, width)
	copy(out, b)
	return out, nil
}

func intToIP(v *big.Int, bits uint) net.IP {
	raw := v.Bytes()
	width := int(bits / 8)
	padded := make([]byte, width)
	copy(padded[width-len(raw):], raw)
	if bits == 32 {
		return net.IP(padded).To4()
	}
	return net.IP(padded)
}

// ASN.1 structures from RFC 3779 §2.2.3.
type ipAddrFamily struct {
	AddressFamily   []byte
	IPAddressChoice asn1.RawValue
}

type ipAddress struct {
	Address asn1.RawValue
}

type ipAddressRange struct {
	Min asn1.BitString
	Max asn1.BitString
}

// ParseIPAddrBlocks parses the raw extnValue OCTET STRING content of an
// id-pe-ipAddrBlocks extension and returns one normalized IPSet per AFI.
// An "inherit" element yields the whole family range.
func ParseIPAddrBlocks(extnValue []byte) (map[uint16]*IPSet, error) {
	var families []ipAddrFamily
	if _, err := asn1.Unmarshal(extnValue, &families); err != nil {
		return nil, err
	}
	sets := make(map[uint16]*IPSet)
	for _, fam := range families {
		if len(fam.AddressFamily) != 2 || fam.AddressFamily[0] != 0x00 {
			return nil, errors.New("rpki: RFC 3779 AFI must be a two-byte encoded family")
		}
		afi := uint16(fam.AddressFamily[1])
		bits, err := familyBits(afi)
		if err != nil {
			return nil, err
		}
		if _, exists := sets[afi]; exists {
			return nil, errors.New("rpki: duplicate AFI in ipAddrBlocks extension")
		}
		set := NewIPSet(afi)
		choice := fam.IPAddressChoice
		if choice.Class != 2 {
			return nil, errors.New("rpki: malformed IPAddressChoice")
		}
		switch choice.Tag {
		case 0: // IPAddressOrRanges, implicit [0] CONSTRUCTED. The content
			// holds the member TLVs directly (no extra SEQUENCE OF wrapper).
			if !choice.IsCompound {
				return nil, errors.New("rpki: malformed IPAddressOrRanges encoding")
			}
			entries, err := unpackMembers(choice.Bytes)
			if err != nil {
				return nil, err
			}
			for _, entry := range entries {
				if err := ingestIPEntry(set, entry, bits); err != nil {
					return nil, err
				}
			}
		case 1: // Inherit ::= NULL, implicit context tag [1], primitive.
			if choice.IsCompound || len(choice.Bytes) != 0 {
				return nil, errors.New("rpki: malformed IP inherit element")
			}
			set.ranges = append(set.ranges, fullRange(bits))
		default:
			return nil, errors.New("rpki: unknown IPAddressChoice tag")
		}
		set.normalize()
		sets[afi] = set
	}
	return sets, nil
}

// ingestIPEntry handles one IPAddressOrRanges member. Two encodings are
// accepted: the context-tagged [0]/[1] form, or a bare universal SEQUENCE
// (produced when the surrounding implicit tag is stripped during parsing).
func ingestIPEntry(set *IPSet, entry asn1.RawValue, bits uint) error {
	if entry.Class == 0 && entry.Tag == tagSequence {
		var addr ipAddress
		if _, err := asn1.Unmarshal(entry.FullBytes, &addr); err != nil {
			return err
		}
		return ingestPrefix(set, addr.Address, bits)
	}
	if entry.Class != 2 {
		return errors.New("rpki: IPAddressOrRanges requires context-specific tags")
	}
	switch entry.Tag {
	case 0: // IPAddress ::= [0] SEQUENCE { address BIT STRING }
		var addr ipAddress
		if _, err := asn1.Unmarshal(entry.Bytes, &addr); err != nil {
			return err
		}
		return ingestPrefix(set, addr.Address, bits)
	case 1: // IPAddressRange ::= [1] SEQUENCE { min BIT STRING, max BIT STRING }
		var rng ipAddressRange
		if _, err := asn1.Unmarshal(entry.Bytes, &rng); err != nil {
			return err
		}
		if err := checkBitStringCanonical(rng.Min); err != nil {
			return err
		}
		if err := checkBitStringCanonical(rng.Max); err != nil {
			return err
		}
		minBytes, err := padToWidth(rng.Min.Bytes, bits)
		if err != nil {
			return err
		}
		maxBytes, err := padToWidth(rng.Max.Bytes, bits)
		if err != nil {
			return err
		}
		return set.AddRange(net.IP(minBytes), net.IP(maxBytes))
	default:
		return errors.New("rpki: unknown IPAddressOrRanges choice")
	}
}

func ingestPrefix(set *IPSet, raw asn1.RawValue, bits uint) error {
	// Walk through any context/sequence wrappers until the universal
	// BIT STRING carrying the prefix is reached.
	current := raw
	for current.Class != 0 || current.Tag != tagBitString {
		if len(current.Bytes) == 0 {
			return errors.New("rpki: malformed IPAddress encoding")
		}
		var next asn1.RawValue
		rest, err := asn1.Unmarshal(current.Bytes, &next)
		if err != nil {
			return err
		}
		if len(rest) != 0 {
			return errors.New("rpki: malformed IPAddress encoding")
		}
		current = next
	}
	inner := current.FullBytes
	var bs asn1.BitString
	if rest, err := asn1.Unmarshal(inner, &bs); err != nil {
		return err
	} else if len(rest) != 0 {
		return errors.New("rpki: malformed IPAddress BIT STRING")
	}
	if err := checkBitStringCanonical(bs); err != nil {
		return err
	}
	if bs.BitLength > int(bits) {
		return errors.New("rpki: RFC 3779 prefix longer than family width")
	}
	return set.AddPrefix(bs.Bytes, bs.BitLength)
}

// IPBlocksFromCertificate extracts and parses the RFC 3779 ipAddrBlocks
// extension from an X.509 certificate. A missing extension yields an empty
// map together with a nil error so callers can apply their own mandatory
// extension policy.
func IPBlocksFromCertificate(cert *x509.Certificate) (map[uint16]*IPSet, error) {
	for _, ext := range cert.Extensions {
		if ext.Id.Equal(oidExtPEIPAddrBlocks) {
			return ParseIPAddrBlocks(ext.Value)
		}
	}
	return map[uint16]*IPSet{}, nil
}

// checkBitStringCanonical rejects BIT STRINGs with non-zero unused trailing
// bits and lengths inconsistent with their body.
// unpackMembers splits a buffer of concatenated DER TLVs (the content of a
// constructed type) into its member RawValues.
func unpackMembers(data []byte) ([]asn1.RawValue, error) {
	var members []asn1.RawValue
	remaining := data
	for len(remaining) > 0 {
		var member asn1.RawValue
		var err error
		remaining, err = asn1.Unmarshal(remaining, &member)
		if err != nil {
			return nil, err
		}
		members = append(members, member)
	}
	return members, nil
}

// checkBitStringCanonical rejects BIT STRINGs with non-zero unused trailing
// bits and lengths inconsistent with their body.
func checkBitStringCanonical(bs asn1.BitString) error {
	if bs.BitLength < 0 {
		return errors.New("rpki: negative BIT STRING length")
	}
	expectedBytes := (bs.BitLength + 7) / 8
	if len(bs.Bytes) != expectedBytes {
		return errors.New("rpki: BIT STRING length/body mismatch")
	}
	if len(bs.Bytes) == 0 {
		return nil
	}
	unused := (8 - bs.BitLength%8) % 8
	if unused != 0 && bs.Bytes[len(bs.Bytes)-1]&((1<<unused)-1) != 0 {
		return errors.New("rpki: BIT STRING unused trailing bits are not zero")
	}
	return nil
}
