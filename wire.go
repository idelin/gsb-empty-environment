package evpn

import (
	"encoding/binary"
	"fmt"
	"net/netip"
)

const (
	afiEVPN  uint16 = 25
	safiEVPN uint8  = 70

	extCommunityMACMobility uint8 = 0x06
)

func appendUint24(dst []byte, v uint32) []byte {
	return append(dst, byte(v>>16), byte(v>>8), byte(v))
}

func readUint24(b []byte) uint32 {
	return uint32(b[0])<<16 | uint32(b[1])<<8 | uint32(b[2])
}

func ipBytes(a netip.Addr) ([]byte, error) {
	a = normalizeAddr(a)
	if !a.IsValid() {
		return nil, fmt.Errorf("%w: invalid IP address", ErrInvalidRoute)
	}
	if a.Is4() {
		v4 := a.As4()
		return v4[:], nil
	}
	v6 := a.As16()
	return v6[:], nil
}

// MarshalNLRI encodes a single EVPN route as an NLRI (route type, length,
// value). It is the inverse of ParseNLRI.
func MarshalNLRI(route Route) ([]byte, error) {
	r, err := route.normalizeFields()
	if err != nil {
		return nil, err
	}
	var value []byte
	switch r.Type {
	case RouteTypeEthernetAutoDiscovery:
		value = make([]byte, 0, 25)
		value = append(value, r.RD[:]...)
		value = append(value, r.ESI[:]...)
		value = binary.BigEndian.AppendUint32(value, r.EthTag)
		value = appendUint24(value, r.Label)
	case RouteTypeMACIPAdvertisement:
		ip, err := optionalIPBytes(r.IP)
		if err != nil {
			return nil, err
		}
		value = make([]byte, 0, 33+len(ip))
		value = append(value, r.RD[:]...)
		value = append(value, r.ESI[:]...)
		value = binary.BigEndian.AppendUint32(value, r.EthTag)
		value = append(value, 6)
		value = append(value, r.MAC[:]...)
		value = append(value, byte(len(ip)))
		value = append(value, ip...)
		value = appendUint24(value, r.Label)
	case RouteTypeInclusiveMulticast:
		origin := r.AdvertisingVTEP()
		if !origin.IsValid() {
			return nil, fmt.Errorf("%w: type 3 route requires an originator IP", ErrInvalidRoute)
		}
		ip, err := ipBytes(origin)
		if err != nil {
			return nil, err
		}
		value = make([]byte, 0, 16+len(ip))
		value = append(value, r.RD[:]...)
		value = binary.BigEndian.AppendUint32(value, r.EthTag)
		value = append(value, byte(len(ip)))
		value = append(value, ip...)
		value = appendUint24(value, r.Label)
	case RouteTypeIPPrefix:
		family := 4
		if r.Prefix.Addr().Is6() {
			family = 16
		}
		prefixIP, err := ipBytesFamily(r.Prefix.Addr(), family)
		if err != nil {
			return nil, err
		}
		gw := r.GatewayIP
		if !gw.IsValid() {
			gw = r.Prefix.Addr()
		}
		gwIP, err := ipBytesFamily(gw, family)
		if err != nil {
			return nil, err
		}
		value = make([]byte, 0, 26+len(prefixIP)+len(gwIP))
		value = append(value, r.RD[:]...)
		value = append(value, r.ESI[:]...)
		value = binary.BigEndian.AppendUint32(value, r.EthTag)
		value = append(value, byte(r.Prefix.Bits()))
		value = append(value, prefixIP...)
		value = append(value, gwIP...)
		value = appendUint24(value, r.Label)
	default:
		return nil, fmt.Errorf("%w: %d", ErrUnsupportedRouteType, uint8(r.Type))
	}
	if len(value) > 0xff {
		return nil, fmt.Errorf("%w: NLRI too long (%d)", ErrInvalidRoute, len(value))
	}
	out := make([]byte, 0, 2+len(value))
	out = append(out, byte(r.Type), byte(len(value)))
	out = append(out, value...)
	return out, nil
}

// MarshalEVPNNLRI is an alias for MarshalNLRI.
func MarshalEVPNNLRI(route Route) ([]byte, error) { return MarshalNLRI(route) }

// MarshalNLRIList encodes a concatenated sequence of EVPN NLRIs.
func MarshalNLRIList(routes []Route) ([]byte, error) {
	var out []byte
	for _, route := range routes {
		encoded, err := MarshalNLRI(route)
		if err != nil {
			return nil, err
		}
		out = append(out, encoded...)
	}
	return out, nil
}

func optionalIPBytes(a netip.Addr) ([]byte, error) {
	if !a.IsValid() {
		return nil, nil
	}
	return ipBytes(a)
}

func ipBytesFamily(a netip.Addr, family int) ([]byte, error) {
	if !a.IsValid() {
		return nil, fmt.Errorf("%w: invalid IP address", ErrInvalidRoute)
	}
	switch family {
	case 4:
		a = normalizeAddr(a)
		if !a.Is4() {
			return nil, fmt.Errorf("%w: expected IPv4 address", ErrInvalidRoute)
		}
		v4 := a.As4()
		return v4[:], nil
	case 16:
		if !a.Is6() {
			return nil, fmt.Errorf("%w: expected IPv6 address", ErrInvalidRoute)
		}
		v6 := a.As16()
		return v6[:], nil
	default:
		return nil, fmt.Errorf("%w: bad address family %d", ErrInvalidRoute, family)
	}
}

// ParseNLRI decodes zero or more concatenated EVPN NLRIs.
func ParseNLRI(data []byte) ([]Route, error) {
	var routes []Route
	for len(data) > 0 {
		if len(data) < 2 {
			return nil, fmt.Errorf("%w: truncated route header", ErrMalformedNLRI)
		}
		typ := RouteType(data[0])
		length := int(data[1])
		data = data[2:]
		if len(data) < length {
			return nil, fmt.Errorf("%w: type %d needs %d bytes, have %d", ErrMalformedNLRI, typ, length, len(data))
		}
		value := data[:length]
		data = data[length:]
		r, err := parseNLRIValue(typ, value)
		if err != nil {
			return nil, err
		}
		routes = append(routes, r)
	}
	return routes, nil
}

// ParseEVPNNLRI is an alias for ParseNLRI.
func ParseEVPNNLRI(data []byte) ([]Route, error) { return ParseNLRI(data) }

func parseNLRIValue(typ RouteType, value []byte) (Route, error) {
	r := Route{Type: typ}
	switch typ {
	case RouteTypeEthernetAutoDiscovery:
		if len(value) != 25 && len(value) != 26 {
			return Route{}, fmt.Errorf("%w: type 1 length %d", ErrMalformedNLRI, len(value))
		}
		copy(r.RD[:], value[0:8])
		copy(r.ESI[:], value[8:18])
		r.EthTag = binary.BigEndian.Uint32(value[18:22])
		r.Label = readUint24(value[22:25])
		r.VNI = r.Label
	case RouteTypeMACIPAdvertisement:
		if len(value) < 33 {
			return Route{}, fmt.Errorf("%w: type 2 length %d", ErrMalformedNLRI, len(value))
		}
		off := 0
		copy(r.RD[:], value[off:off+8])
		off += 8
		copy(r.ESI[:], value[off:off+10])
		off += 10
		r.EthTag = binary.BigEndian.Uint32(value[off : off+4])
		off += 4
		macLen := int(value[off])
		off++
		if macLen != 6 || off+macLen > len(value) {
			return Route{}, fmt.Errorf("%w: type 2 MAC length %d", ErrMalformedNLRI, macLen)
		}
		copy(r.MAC[:], value[off:off+macLen])
		off += macLen
		if off >= len(value) {
			return Route{}, fmt.Errorf("%w: type 2 missing IP length", ErrMalformedNLRI)
		}
		ipLen := int(value[off])
		off++
		if ipLen != 0 && ipLen != 4 && ipLen != 16 {
			return Route{}, fmt.Errorf("%w: type 2 IP length %d", ErrMalformedNLRI, ipLen)
		}
		if off+ipLen > len(value) {
			return Route{}, fmt.Errorf("%w: type 2 truncated IP", ErrMalformedNLRI)
		}
		if ipLen != 0 {
			r.IP = addrFromSlice(value[off : off+ipLen])
		}
		off += ipLen
		if off+3 > len(value) {
			return Route{}, fmt.Errorf("%w: type 2 missing label", ErrMalformedNLRI)
		}
		r.Label = readUint24(value[off : off+3])
		r.VNI = r.Label
		off += 3
		if remaining := len(value) - off; remaining != 0 && remaining != 3 {
			return Route{}, fmt.Errorf("%w: type 2 trailing %d bytes", ErrMalformedNLRI, remaining)
		}
	case RouteTypeInclusiveMulticast:
		if len(value) < 20 {
			return Route{}, fmt.Errorf("%w: type 3 length %d", ErrMalformedNLRI, len(value))
		}
		copy(r.RD[:], value[0:8])
		r.EthTag = binary.BigEndian.Uint32(value[8:12])
		ipLen := int(value[12])
		if ipLen != 4 && ipLen != 16 {
			return Route{}, fmt.Errorf("%w: type 3 IP length %d", ErrMalformedNLRI, ipLen)
		}
		if 13+ipLen+3 > len(value) {
			return Route{}, fmt.Errorf("%w: type 3 truncated", ErrMalformedNLRI)
		}
		r.Origin = addrFromSlice(value[13 : 13+ipLen])
		r.NextHop = r.Origin
		r.Label = readUint24(value[13+ipLen : 13+ipLen+3])
		r.VNI = r.Label
	case RouteTypeIPPrefix:
		if len(value) < 34 {
			return Route{}, fmt.Errorf("%w: type 5 length %d", ErrMalformedNLRI, len(value))
		}
		copy(r.RD[:], value[0:8])
		copy(r.ESI[:], value[8:18])
		r.EthTag = binary.BigEndian.Uint32(value[18:22])
		prefixLen := int(value[22])
		rest := len(value) - 23
		var familyLen int
		switch rest {
		case 11:
			familyLen = 4
		case 35:
			familyLen = 16
		default:
			return Route{}, fmt.Errorf("%w: type 5 length %d with prefix length %d", ErrMalformedNLRI, len(value), prefixLen)
		}
		maxBits := familyLen * 8
		if prefixLen < 0 || prefixLen > maxBits {
			return Route{}, fmt.Errorf("%w: type 5 prefix length %d", ErrMalformedNLRI, prefixLen)
		}
		addr := addrFromSliceRaw(value[23 : 23+familyLen])
		r.Prefix = netip.PrefixFrom(addr, prefixLen).Masked()
		gwOff := 23 + familyLen
		r.GatewayIP = addrFromSlice(value[gwOff : gwOff+familyLen])
		r.Label = readUint24(value[gwOff+familyLen : gwOff+familyLen+3])
		r.VNI = r.Label
	default:
		return Route{}, fmt.Errorf("%w: %d", ErrUnsupportedRouteType, uint8(typ))
	}
	return r, nil
}

func addrFromSlice(b []byte) netip.Addr {
	switch len(b) {
	case 4:
		var v [4]byte
		copy(v[:], b)
		return netip.AddrFrom4(v)
	case 16:
		var v [16]byte
		copy(v[:], b)
		return normalizeAddr(netip.AddrFrom16(v))
	default:
		return netip.Addr{}
	}
}

func addrFromSliceRaw(b []byte) netip.Addr {
	switch len(b) {
	case 4:
		var v [4]byte
		copy(v[:], b)
		return netip.AddrFrom4(v)
	case 16:
		var v [16]byte
		copy(v[:], b)
		return netip.AddrFrom16(v)
	default:
		return netip.Addr{}
	}
}

// ExtendedCommunity is an 8-byte BGP extended community.
type ExtendedCommunity struct {
	Type    uint8   `json:"type"`
	SubType uint8   `json:"subtype"`
	Value   [6]byte `json:"value"`
}

func (ec ExtendedCommunity) MarshalBinary() []byte {
	out := make([]byte, 8)
	out[0] = ec.Type
	out[1] = ec.SubType
	copy(out[2:], ec.Value[:])
	return out
}

// ParseExtendedCommunities decodes a path-attribute value containing one or
// more 8-byte extended communities.
func ParseExtendedCommunities(data []byte) ([]ExtendedCommunity, error) {
	if len(data)%8 != 0 {
		return nil, fmt.Errorf("%w: extended community length %d", ErrMalformedUpdate, len(data))
	}
	out := make([]ExtendedCommunity, 0, len(data)/8)
	for len(data) > 0 {
		var ec ExtendedCommunity
		ec.Type = data[0]
		ec.SubType = data[1]
		copy(ec.Value[:], data[2:8])
		out = append(out, ec)
		data = data[8:]
	}
	return out, nil
}

// MACMobilityFromCommunity decodes an RFC 7432 MAC Mobility extended
// community. It reports false when ec is a different community.
func MACMobilityFromCommunity(ec ExtendedCommunity) (MACMobility, bool) {
	if ec.Type != extCommunityMACMobility || ec.SubType != 0 {
		return MACMobility{}, false
	}
	return MACMobility{
		Sticky:  ec.Value[0]&0x01 != 0,
		Seq:     binary.BigEndian.Uint32(ec.Value[2:6]),
		Present: true,
	}, true
}

// ParseMACMobility decodes a standalone MAC Mobility extended community.
func ParseMACMobility(data []byte) (MACMobility, error) {
	if len(data) != 8 {
		return MACMobility{}, fmt.Errorf("%w: MAC mobility length %d", ErrMalformedUpdate, len(data))
	}
	ec := ExtendedCommunity{Type: data[0], SubType: data[1]}
	copy(ec.Value[:], data[2:8])
	m, ok := MACMobilityFromCommunity(ec)
	if !ok {
		return MACMobility{}, fmt.Errorf("%w: not a MAC mobility community", ErrMalformedUpdate)
	}
	return m, nil
}

// MarshalMACMobility encodes a MAC Mobility extended community.
func MarshalMACMobility(m MACMobility) []byte {
	out := make([]byte, 8)
	out[0] = extCommunityMACMobility
	out[1] = 0
	if m.Sticky {
		out[2] = 0x01
	}
	binary.BigEndian.PutUint32(out[4:8], m.Seq)
	return out
}

// ApplyExtendedCommunity applies a community to the route. Only the MAC
// Mobility community currently changes route state.
func (r *Route) ApplyExtendedCommunity(ec ExtendedCommunity) {
	if m, ok := MACMobilityFromCommunity(ec); ok {
		r.Mobility = m
	}
}

// PathAttribute is a decoded BGP path attribute.
type PathAttribute struct {
	Flags uint8  `json:"flags"`
	Type  uint8  `json:"type"`
	Value []byte `json:"value,omitempty"`
}

// BGPUpdate is the EVPN-relevant portion of a BGP UPDATE message.
type BGPUpdate struct {
	Routes              []Route             `json:"routes,omitempty"`
	Withdrawals         []Route             `json:"withdrawals,omitempty"`
	NextHop             netip.Addr          `json:"next_hop,omitempty"`
	ExtendedCommunities []ExtendedCommunity `json:"extended_communities,omitempty"`
	PathAttributes      []PathAttribute     `json:"path_attributes,omitempty"`
	NLRI                []netip.Prefix      `json:"nlri,omitempty"`
}

// ParseBGPUpdate parses a BGP UPDATE message body or a complete BGP message
// with the standard 19-byte header. EVPN MP_REACH and MP_UNREACH attributes
// are decoded, and MAC Mobility communities are applied to advertised routes.
func ParseBGPUpdate(data []byte) (*BGPUpdate, error) {
	return ParseBGPUpdateFrom(data, netip.Addr{})
}

// ParseBGPUpdateFrom is ParseBGPUpdate with a peer address used to populate
// the origin of withdrawn routes (which carry no next hop).
func ParseBGPUpdateFrom(data []byte, peer netip.Addr) (*BGPUpdate, error) {
	if len(data) >= 19 && data[18] == 2 && allFF(data[:16]) {
		length := int(binary.BigEndian.Uint16(data[16:18]))
		if length < 19 || length > len(data) {
			return nil, fmt.Errorf("%w: bad message length %d", ErrMalformedUpdate, length)
		}
		data = data[19:length]
	}
	if len(data) < 4 {
		return nil, fmt.Errorf("%w: short UPDATE body", ErrMalformedUpdate)
	}
	update := &BGPUpdate{}
	withdrawnLen := int(binary.BigEndian.Uint16(data[0:2]))
	if 2+withdrawnLen > len(data) {
		return nil, fmt.Errorf("%w: withdrawn length %d", ErrMalformedUpdate, withdrawnLen)
	}
	if withdrawnLen > 0 {
		prefixes, err := parseIPv4NLRI(data[2 : 2+withdrawnLen])
		if err == nil {
			update.NLRI = append(update.NLRI, prefixes...)
		}
	}
	off := 2 + withdrawnLen
	if off+2 > len(data) {
		return nil, fmt.Errorf("%w: missing path attribute length", ErrMalformedUpdate)
	}
	attrLen := int(binary.BigEndian.Uint16(data[off : off+2]))
	off += 2
	if off+attrLen > len(data) {
		return nil, fmt.Errorf("%w: path attribute length %d", ErrMalformedUpdate, attrLen)
	}
	attrs, err := parsePathAttributes(data[off : off+attrLen])
	if err != nil {
		return nil, err
	}
	update.PathAttributes = attrs

	for _, attr := range attrs {
		switch attr.Type {
		case 3: // NEXT_HOP
			if len(attr.Value) == 4 {
				update.NextHop = addrFromSlice(attr.Value)
			}
		case 14: // MP_REACH_NLRI
			routes, nh, err := parseMPReach(attr.Value)
			if err != nil {
				return nil, err
			}
			if nh.IsValid() {
				update.NextHop = nh
			}
			update.Routes = append(update.Routes, routes...)
		case 15: // MP_UNREACH_NLRI
			routes, err := parseMPUnreach(attr.Value, peer)
			if err != nil {
				return nil, err
			}
			update.Withdrawals = append(update.Withdrawals, routes...)
		case 16: // EXTENDED_COMMUNITIES
			ecs, err := ParseExtendedCommunities(attr.Value)
			if err != nil {
				return nil, err
			}
			update.ExtendedCommunities = append(update.ExtendedCommunities, ecs...)
		}
	}

	for i := range update.Routes {
		if !update.Routes[i].Origin.IsValid() {
			update.Routes[i].Origin = update.NextHop
			update.Routes[i].NextHop = update.NextHop
		}
		for _, ec := range update.ExtendedCommunities {
			update.Routes[i].ApplyExtendedCommunity(ec)
		}
	}
	for i := range update.Withdrawals {
		if !update.Withdrawals[i].Origin.IsValid() {
			origin := normalizeAddr(peer)
			if !origin.IsValid() {
				origin = update.NextHop
			}
			update.Withdrawals[i].Origin = origin
			update.Withdrawals[i].NextHop = origin
		}
	}
	off += attrLen
	if off < len(data) {
		prefixes, err := parseIPv4NLRI(data[off:])
		if err != nil {
			return nil, err
		}
		update.NLRI = append(update.NLRI, prefixes...)
	}
	return update, nil
}

// ParseUpdate is an alias for ParseBGPUpdate.
func ParseUpdate(data []byte) (*BGPUpdate, error) { return ParseBGPUpdate(data) }

func allFF(b []byte) bool {
	for _, v := range b {
		if v != 0xff {
			return false
		}
	}
	return true
}

func parsePathAttributes(data []byte) ([]PathAttribute, error) {
	var attrs []PathAttribute
	for len(data) > 0 {
		if len(data) < 3 {
			return nil, fmt.Errorf("%w: truncated path attribute", ErrMalformedUpdate)
		}
		flags := data[0]
		typ := data[1]
		data = data[2:]
		var length int
		if flags&0x10 != 0 {
			if len(data) < 2 {
				return nil, fmt.Errorf("%w: truncated extended attribute length", ErrMalformedUpdate)
			}
			length = int(binary.BigEndian.Uint16(data[0:2]))
			data = data[2:]
		} else {
			length = int(data[0])
			data = data[1:]
		}
		if len(data) < length {
			return nil, fmt.Errorf("%w: path attribute %d needs %d bytes", ErrMalformedUpdate, typ, length)
		}
		value := append([]byte(nil), data[:length]...)
		data = data[length:]
		attrs = append(attrs, PathAttribute{Flags: flags, Type: typ, Value: value})
	}
	return attrs, nil
}

func parseMPReach(value []byte) ([]Route, netip.Addr, error) {
	if len(value) < 5 {
		return nil, netip.Addr{}, fmt.Errorf("%w: short MP_REACH", ErrMalformedUpdate)
	}
	afi := binary.BigEndian.Uint16(value[0:2])
	safi := value[2]
	nhLen := int(value[3])
	if 4+nhLen+1 > len(value) {
		return nil, netip.Addr{}, fmt.Errorf("%w: truncated MP_REACH next hop", ErrMalformedUpdate)
	}
	nhBytes := value[4 : 4+nhLen]
	var nh netip.Addr
	switch {
	case len(nhBytes) == 4:
		nh = addrFromSlice(nhBytes)
	case len(nhBytes) >= 16:
		nh = addrFromSlice(nhBytes[:16])
	}
	if afi != afiEVPN || safi != safiEVPN {
		return nil, nh, nil
	}
	if !nh.IsValid() {
		return nil, nh, fmt.Errorf("%w: EVPN MP_REACH has no next hop", ErrMalformedUpdate)
	}
	nlri := value[5+nhLen:]
	routes, err := ParseNLRI(nlri)
	if err != nil {
		return nil, nh, err
	}
	for i := range routes {
		routes[i].NextHop = nh
		// A type-3 NLRI carries its own originator IP; do not overwrite it
		// with the BGP next hop.
		if !routes[i].Origin.IsValid() {
			routes[i].Origin = nh
		}
	}
	return routes, nh, nil
}

func parseMPUnreach(value []byte, peer netip.Addr) ([]Route, error) {
	if len(value) < 3 {
		return nil, fmt.Errorf("%w: short MP_UNREACH", ErrMalformedUpdate)
	}
	afi := binary.BigEndian.Uint16(value[0:2])
	safi := value[2]
	if afi != afiEVPN || safi != safiEVPN {
		return nil, nil
	}
	routes, err := ParseNLRI(value[3:])
	if err != nil {
		return nil, err
	}
	peer = normalizeAddr(peer)
	for i := range routes {
		if !routes[i].Origin.IsValid() {
			routes[i].Origin = peer
		}
		if !routes[i].NextHop.IsValid() {
			routes[i].NextHop = routes[i].Origin
		}
	}
	return routes, nil
}

func parseIPv4NLRI(data []byte) ([]netip.Prefix, error) {
	var out []netip.Prefix
	for len(data) > 0 {
		bits := int(data[0])
		data = data[1:]
		if bits > 32 {
			return nil, fmt.Errorf("%w: IPv4 prefix length %d", ErrMalformedUpdate, bits)
		}
		n := (bits + 7) / 8
		if len(data) < n {
			return nil, fmt.Errorf("%w: truncated IPv4 NLRI", ErrMalformedUpdate)
		}
		var v [4]byte
		copy(v[:], data[:n])
		data = data[n:]
		out = append(out, netip.PrefixFrom(netip.AddrFrom4(v), bits).Masked())
	}
	return out, nil
}

// MarshalBGPUpdate builds a complete BGP UPDATE message carrying EVPN
// routes and withdrawals. All routes must be reachable through nextHop.
func MarshalBGPUpdate(nextHop netip.Addr, routes, withdrawals []Route) ([]byte, error) {
	var attrs []PathAttribute
	if len(routes) > 0 {
		nh, err := ipBytes(nextHop)
		if err != nil {
			return nil, err
		}
		var value []byte
		value = binary.BigEndian.AppendUint16(value, afiEVPN)
		value = append(value, safiEVPN)
		value = append(value, byte(len(nh)))
		value = append(value, nh...)
		value = append(value, 0)
		for _, r := range routes {
			enc, err := MarshalNLRI(r)
			if err != nil {
				return nil, err
			}
			value = append(value, enc...)
		}
		attrs = append(attrs, PathAttribute{Flags: 0x80, Type: 14, Value: value})
	}
	if len(withdrawals) > 0 {
		var value []byte
		value = binary.BigEndian.AppendUint16(value, afiEVPN)
		value = append(value, safiEVPN)
		for _, r := range withdrawals {
			enc, err := MarshalNLRI(r)
			if err != nil {
				return nil, err
			}
			value = append(value, enc...)
		}
		attrs = append(attrs, PathAttribute{Flags: 0x80, Type: 15, Value: value})
	}
	var communities []byte
	seen := make(map[MACMobility]bool)
	for _, r := range routes {
		if !r.Mobility.Sticky && !r.Mobility.Present {
			continue
		}
		if seen[r.Mobility] {
			continue
		}
		seen[r.Mobility] = true
		communities = append(communities, MarshalMACMobility(r.Mobility)...)
	}
	if len(communities) > 0 {
		attrs = append(attrs, PathAttribute{Flags: 0xc0, Type: 16, Value: communities})
	}

	var attrBytes []byte
	for _, attr := range attrs {
		flags := attr.Flags
		if len(attr.Value) > 0xff {
			flags |= 0x10
			attrBytes = append(attrBytes, flags, attr.Type)
			attrBytes = binary.BigEndian.AppendUint16(attrBytes, uint16(len(attr.Value)))
		} else {
			attrBytes = append(attrBytes, flags, attr.Type, byte(len(attr.Value)))
		}
		attrBytes = append(attrBytes, attr.Value...)
	}
	body := make([]byte, 0, 4+len(attrBytes))
	body = binary.BigEndian.AppendUint16(body, 0)
	body = binary.BigEndian.AppendUint16(body, uint16(len(attrBytes)))
	body = append(body, attrBytes...)

	msg := make([]byte, 19, 19+len(body))
	for i := 0; i < 16; i++ {
		msg[i] = 0xff
	}
	binary.BigEndian.PutUint16(msg[16:18], uint16(19+len(body)))
	msg[18] = 2
	return append(msg, body...), nil
}
