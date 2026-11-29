package ospfv3

import (
	"encoding/binary"
	"fmt"
	"net/netip"
)

// RouterLink is one link description in a Router-LSA.  OSPFv3 does not carry
// IPv6 prefixes in these links; they describe topology only.
type RouterLink struct {
	Type                RouterLinkType
	Metric              uint16
	InterfaceID         uint32
	NeighborInterfaceID uint32
	NeighborRouterID    RouterID
}

// P2PLink builds a point-to-point Router-LSA link.
func P2PLink(metric uint16, localInterfaceID, neighborInterfaceID uint32, neighbor RouterID) RouterLink {
	return RouterLink{
		Type:                LinkTypePointToPoint,
		Metric:              metric,
		InterfaceID:         localInterfaceID,
		NeighborInterfaceID: neighborInterfaceID,
		NeighborRouterID:    neighbor,
	}
}

// VirtualLink builds a virtual Router-LSA link.
func VirtualLink(metric uint16, localInterfaceID, neighborInterfaceID uint32, neighbor RouterID) RouterLink {
	return RouterLink{
		Type:                LinkTypeVirtualLink,
		Metric:              metric,
		InterfaceID:         localInterfaceID,
		NeighborInterfaceID: neighborInterfaceID,
		NeighborRouterID:    neighbor,
	}
}

// TransitLink builds a link to a transit network.  drInterfaceID and dr are
// the Interface ID and Router ID of the Designated Router, which identify the
// Network-LSA.
func TransitLink(metric uint16, localInterfaceID, drInterfaceID uint32, dr RouterID) RouterLink {
	return RouterLink{
		Type:                LinkTypeTransitNetwork,
		Metric:              metric,
		InterfaceID:         localInterfaceID,
		NeighborInterfaceID: drInterfaceID,
		NeighborRouterID:    dr,
	}
}

// RouterLSA is the body of a Router-LSA (LS type 0x2001).
type RouterLSA struct {
	Flags   uint8
	Options uint32
	Links   []RouterLink
}

// ParseRouterBody decodes a Router-LSA body.
func ParseRouterBody(body []byte) (*RouterLSA, error) {
	if len(body) < 6 {
		return nil, fmt.Errorf("%w: Router-LSA body is %d bytes", ErrMalformedLSA, len(body))
	}
	count := int(binary.BigEndian.Uint16(body[4:6]))
	want := 6 + 16*count
	if len(body) != want {
		return nil, fmt.Errorf("%w: Router-LSA has %d links but body is %d bytes, want %d",
			ErrMalformedLSA, count, len(body), want)
	}
	r := &RouterLSA{
		Flags:   body[0],
		Options: uint32(body[1])<<16 | uint32(body[2])<<8 | uint32(body[3]),
		Links:   make([]RouterLink, 0, count),
	}
	for i := 0; i < count; i++ {
		off := 6 + 16*i
		r.Links = append(r.Links, RouterLink{
			Type:                RouterLinkType(body[off]),
			Metric:              binary.BigEndian.Uint16(body[off+2 : off+4]),
			InterfaceID:         binary.BigEndian.Uint32(body[off+4 : off+8]),
			NeighborInterfaceID: binary.BigEndian.Uint32(body[off+8 : off+12]),
			NeighborRouterID:    RouterID(binary.BigEndian.Uint32(body[off+12 : off+16])),
		})
	}
	return r, nil
}

// MarshalBody encodes a Router-LSA body.
func (r *RouterLSA) MarshalBody() ([]byte, error) {
	if r == nil {
		return nil, fmt.Errorf("%w: nil Router-LSA body", ErrMalformedLSA)
	}
	if r.Options > 0xFFFFFF {
		return nil, fmt.Errorf("%w: Router-LSA options 0x%x exceed 24 bits", ErrMalformedLSA, r.Options)
	}
	if len(r.Links) > 0xFFFF {
		return nil, fmt.Errorf("%w: too many Router-LSA links: %d", ErrMalformedLSA, len(r.Links))
	}
	body := make([]byte, 6+16*len(r.Links))
	body[0] = r.Flags
	body[1] = byte(r.Options >> 16)
	body[2] = byte(r.Options >> 8)
	body[3] = byte(r.Options)
	binary.BigEndian.PutUint16(body[4:6], uint16(len(r.Links)))
	for i, link := range r.Links {
		off := 6 + 16*i
		body[off] = byte(link.Type)
		binary.BigEndian.PutUint16(body[off+2:off+4], link.Metric)
		binary.BigEndian.PutUint32(body[off+4:off+8], link.InterfaceID)
		binary.BigEndian.PutUint32(body[off+8:off+12], link.NeighborInterfaceID)
		binary.BigEndian.PutUint32(body[off+12:off+16], uint32(link.NeighborRouterID))
	}
	return body, nil
}

// NetworkLSA is the body of a Network-LSA (LS type 0x2002).
type NetworkLSA struct {
	Options         uint32
	AttachedRouters []RouterID
}

// ParseNetworkBody decodes a Network-LSA body.
func ParseNetworkBody(body []byte) (*NetworkLSA, error) {
	if len(body) < 6 {
		return nil, fmt.Errorf("%w: Network-LSA body is %d bytes", ErrMalformedLSA, len(body))
	}
	count := int(binary.BigEndian.Uint16(body[4:6]))
	want := 6 + 4*count
	if len(body) != want {
		return nil, fmt.Errorf("%w: Network-LSA has %d routers but body is %d bytes, want %d",
			ErrMalformedLSA, count, len(body), want)
	}
	n := &NetworkLSA{
		Options:         uint32(body[1])<<16 | uint32(body[2])<<8 | uint32(body[3]),
		AttachedRouters: make([]RouterID, 0, count),
	}
	for i := 0; i < count; i++ {
		off := 6 + 4*i
		n.AttachedRouters = append(n.AttachedRouters, RouterID(binary.BigEndian.Uint32(body[off:off+4])))
	}
	return n, nil
}

// MarshalBody encodes a Network-LSA body.
func (n *NetworkLSA) MarshalBody() ([]byte, error) {
	if n == nil {
		return nil, fmt.Errorf("%w: nil Network-LSA body", ErrMalformedLSA)
	}
	if n.Options > 0xFFFFFF {
		return nil, fmt.Errorf("%w: Network-LSA options 0x%x exceed 24 bits", ErrMalformedLSA, n.Options)
	}
	if len(n.AttachedRouters) > 0xFFFF {
		return nil, fmt.Errorf("%w: too many Network-LSA routers: %d", ErrMalformedLSA, len(n.AttachedRouters))
	}
	body := make([]byte, 6+4*len(n.AttachedRouters))
	body[1] = byte(n.Options >> 16)
	body[2] = byte(n.Options >> 8)
	body[3] = byte(n.Options)
	binary.BigEndian.PutUint16(body[4:6], uint16(len(n.AttachedRouters)))
	for i, router := range n.AttachedRouters {
		binary.BigEndian.PutUint32(body[6+4*i:10+4*i], uint32(router))
	}
	return body, nil
}

// Prefix is one IPv6 prefix in an Intra-Area-Prefix-LSA.
type Prefix struct {
	Prefix  netip.Prefix
	Options uint8
	Metric  uint16
}

// Validate checks that the prefix is a valid IPv6 prefix.
func (p Prefix) Validate() error {
	if !p.Prefix.IsValid() || !p.Prefix.Addr().Is6() {
		return fmt.Errorf("%w: %s", ErrInvalidPrefix, p.Prefix)
	}
	return nil
}

// IntraAreaPrefixLSA is the body of an Intra-Area-Prefix-LSA (LS type 0x2009).
type IntraAreaPrefixLSA struct {
	ReferenceType        uint16
	ReferenceLinkStateID uint32
	ReferenceRouter      RouterID
	Prefixes             []Prefix
}

// ParseIntraAreaPrefixBody decodes an Intra-Area-Prefix-LSA body.
func ParseIntraAreaPrefixBody(body []byte) (*IntraAreaPrefixLSA, error) {
	if len(body) < 12 {
		return nil, fmt.Errorf("%w: Intra-Area-Prefix-LSA body is %d bytes", ErrMalformedLSA, len(body))
	}
	p := &IntraAreaPrefixLSA{
		ReferenceType:        binary.BigEndian.Uint16(body[2:4]),
		ReferenceLinkStateID: binary.BigEndian.Uint32(body[4:8]),
		ReferenceRouter:      RouterID(binary.BigEndian.Uint32(body[8:12])),
	}
	// The first two bytes are the prefix count and the next two are the
	// reference LS type.
	count := int(binary.BigEndian.Uint16(body[0:2]))
	if count > (len(body)-12)/4 {
		return nil, fmt.Errorf("%w: prefix count %d exceeds body", ErrMalformedLSA, count)
	}
	off := 12
	p.Prefixes = make([]Prefix, 0, count)
	for i := 0; i < count; i++ {
		if off+4 > len(body) {
			return nil, fmt.Errorf("%w: truncated prefix %d of %d", ErrMalformedLSA, i+1, count)
		}
		bits := int(body[off])
		if bits > 128 {
			return nil, fmt.Errorf("%w: prefix length %d", ErrInvalidPrefix, bits)
		}
		addrBytes := ((bits + 31) / 32) * 4
		if off+4+addrBytes > len(body) {
			return nil, fmt.Errorf("%w: truncated address for prefix %d of %d", ErrMalformedLSA, i+1, count)
		}
		var addr [16]byte
		copy(addr[:], body[off+4:off+4+addrBytes])
		prefix := netip.PrefixFrom(netip.AddrFrom16(addr), bits).Masked()
		p.Prefixes = append(p.Prefixes, Prefix{
			Prefix:  prefix,
			Options: body[off+1],
			Metric:  binary.BigEndian.Uint16(body[off+2 : off+4]),
		})
		off += 4 + addrBytes
	}
	if off != len(body) {
		return nil, fmt.Errorf("%w: %d trailing bytes in Intra-Area-Prefix-LSA", ErrMalformedLSA, len(body)-off)
	}
	return p, nil
}

// MarshalBody encodes an Intra-Area-Prefix-LSA body.
func (p *IntraAreaPrefixLSA) MarshalBody() ([]byte, error) {
	if p == nil {
		return nil, fmt.Errorf("%w: nil Intra-Area-Prefix-LSA body", ErrMalformedLSA)
	}
	if len(p.Prefixes) > 0xFFFF {
		return nil, fmt.Errorf("%w: too many prefixes: %d", ErrMalformedLSA, len(p.Prefixes))
	}
	body := make([]byte, 12, 12+16*len(p.Prefixes))
	binary.BigEndian.PutUint16(body[0:2], uint16(len(p.Prefixes)))
	binary.BigEndian.PutUint16(body[2:4], p.ReferenceType)
	binary.BigEndian.PutUint32(body[4:8], p.ReferenceLinkStateID)
	binary.BigEndian.PutUint32(body[8:12], uint32(p.ReferenceRouter))
	for i, prefix := range p.Prefixes {
		if err := prefix.Validate(); err != nil {
			return nil, fmt.Errorf("prefix %d: %w", i, err)
		}
		prefix = Prefix{Prefix: prefix.Prefix.Masked(), Options: prefix.Options, Metric: prefix.Metric}
		bits := prefix.Prefix.Bits()
		addr := prefix.Prefix.Addr().As16()
		addrBytes := ((bits + 31) / 32) * 4
		body = append(body, byte(bits), prefix.Options)
		body = binary.BigEndian.AppendUint16(body, prefix.Metric)
		body = append(body, addr[:addrBytes]...)
	}
	return body, nil
}

// RouterBody decodes the LSA as a Router-LSA body.
func (l *LSA) RouterBody() (*RouterLSA, error) {
	if l == nil {
		return nil, ErrNilLSA
	}
	if l.Type != LSATypeRouter {
		return nil, fmt.Errorf("%w: 0x%04x is not a Router-LSA", ErrWrongLSAType, l.Type)
	}
	return ParseRouterBody(l.Body)
}

// NetworkBody decodes the LSA as a Network-LSA body.
func (l *LSA) NetworkBody() (*NetworkLSA, error) {
	if l == nil {
		return nil, ErrNilLSA
	}
	if l.Type != LSATypeNetwork {
		return nil, fmt.Errorf("%w: 0x%04x is not a Network-LSA", ErrWrongLSAType, l.Type)
	}
	return ParseNetworkBody(l.Body)
}

// IntraAreaPrefixBody decodes the LSA as an Intra-Area-Prefix-LSA body.
func (l *LSA) IntraAreaPrefixBody() (*IntraAreaPrefixLSA, error) {
	if l == nil {
		return nil, ErrNilLSA
	}
	if l.Type != LSATypeIntraAreaPrefix {
		return nil, fmt.Errorf("%w: 0x%04x is not an Intra-Area-Prefix-LSA", ErrWrongLSAType, l.Type)
	}
	return ParseIntraAreaPrefixBody(l.Body)
}
