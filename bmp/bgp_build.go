package bmp

import "net"

func wrapBGP(body []byte, msgType uint8) []byte {
	total := BGPHeaderLen + len(body)
	buf := make([]byte, total)
	for i := 0; i < 16; i++ {
		buf[i] = 0xff
	}
	be.PutUint16(buf[16:18], uint16(total))
	buf[18] = msgType
	copy(buf[BGPHeaderLen:], body)
	return buf
}

// BuildBGPOpen constructs a complete BGP OPEN message.
func BuildBGPOpen(asn uint16, holdTime uint16, identifier uint32, optParams []byte) *BGPMessage {
	body := make([]byte, 10+len(optParams))
	body[0] = 4
	be.PutUint16(body[1:3], asn)
	be.PutUint16(body[3:5], holdTime)
	be.PutUint32(body[5:9], identifier)
	body[9] = byte(len(optParams))
	copy(body[10:], optParams)
	raw := wrapBGP(body, BGPTypeOpen)
	return &BGPMessage{Type: BGPTypeOpen, Open: &OpenMessage{
		Version: 4, AS: asn, HoldTime: holdTime,
		Identifier: identifier, OptParams: optParams,
	}, Raw: raw}
}

// BuildBGPKeepalive constructs a BGP KEEPALIVE message.
func BuildBGPKeepalive() *BGPMessage {
	return &BGPMessage{Type: BGPTypeKeepalive, Raw: wrapBGP(nil, BGPTypeKeepalive)}
}

// BuildBGPNotification constructs a NOTIFICATION with an RFC 4271 data field.
func BuildBGPNotification(code, subcode uint8, data []byte) *BGPMessage {
	body := make([]byte, 2+len(data))
	body[0] = code
	body[1] = subcode
	copy(body[2:], data)
	return &BGPMessage{Type: BGPTypeNotification, Raw: wrapBGP(body, BGPTypeNotification)}
}

// UpdateBuilder assembles a BGP UPDATE for encoding (tests and producers).
type UpdateBuilder struct {
	withdrawn []Prefix
	attrs     []BGPAttribute
	nlri      []Prefix
	mpReach   *MPReachNLRI
	mpUnreach *MPUnreachNLRI
}

// NewUpdateBuilder starts an empty UPDATE builder.
func NewUpdateBuilder() *UpdateBuilder { return &UpdateBuilder{} }

// AddNLRI appends an announced prefix to the classic NLRI field.
func (bld *UpdateBuilder) AddNLRI(p Prefix) *UpdateBuilder {
	bld.nlri = append(bld.nlri, p)
	return bld
}

// AddWithdrawn appends a withdrawn prefix to the classic withdrawn field.
func (bld *UpdateBuilder) AddWithdrawn(p Prefix) *UpdateBuilder {
	bld.withdrawn = append(bld.withdrawn, p)
	return bld
}

// AddAttribute appends an encoded path attribute.
func (bld *UpdateBuilder) AddAttribute(attr BGPAttribute) *UpdateBuilder {
	bld.attrs = append(bld.attrs, attr)
	return bld
}

// SetMPReach attaches an MP_REACH_NLRI attribute.
func (bld *UpdateBuilder) SetMPReach(m *MPReachNLRI) *UpdateBuilder {
	bld.mpReach = m
	return bld
}

// SetMPUnreach attaches an MP_UNREACH_NLRI attribute.
func (bld *UpdateBuilder) SetMPUnreach(m *MPUnreachNLRI) *UpdateBuilder {
	bld.mpUnreach = m
	return bld
}

// Build encodes the UPDATE into a complete BGP message.
func (bld *UpdateBuilder) Build() (*BGPMessage, error) {
	attrs := bld.attrs
	if bld.mpReach != nil {
		v, err := encodeMPReach(bld.mpReach)
		if err != nil {
			return nil, err
		}
		attrs = append(attrs, BGPAttribute{
			Flags: AttrFlagOptional, Type: AttrMPReachNLRI, Value: v,
		})
	}
	if bld.mpUnreach != nil {
		v := encodeMPUnreach(bld.mpUnreach)
		attrs = append([]BGPAttribute(nil), attrs...)
		attrs = append(attrs, BGPAttribute{
			Flags: AttrFlagOptional, Type: AttrMPUnreachNLRI, Value: v,
		})
	}
	wd := encodeNLRI(bld.withdrawn)
	nlri := encodeNLRI(bld.nlri)
	attrBuf := encodeAttributes(attrs)
	body := make([]byte, 2+len(wd)+2+len(attrBuf)+len(nlri))
	be.PutUint16(body[0:2], uint16(len(wd)))
	copy(body[2:], wd)
	be.PutUint16(body[2+len(wd):], uint16(len(attrBuf)))
	copy(body[4+len(wd):], attrBuf)
	copy(body[4+len(wd)+len(attrBuf):], nlri)
	raw := wrapBGP(body, BGPTypeUpdate)
	update, err := decodeBGPUpdate(body)
	if err != nil {
		return nil, err
	}
	return &BGPMessage{Type: BGPTypeUpdate, Update: update, Raw: raw}, nil
}

// BuildEndOfRIB builds an End-of-RIB marker for the given AFI/SAFI.
func BuildEndOfRIB(afi uint16, safi uint8) (*BGPMessage, error) {
	if afi == AFIIPv4 && safi == SAFIUnicast {
		return NewUpdateBuilder().Build()
	}
	return NewUpdateBuilder().SetMPUnreach(&MPUnreachNLRI{AFI: afi, SAFI: safi}).Build()
}

func encodeNLRI(prefixes []Prefix) []byte {
	var out []byte
	for _, p := range prefixes {
		octets := int((p.PrefixLen + 7) / 8)
		out = append(out, p.PrefixLen)
		if p.AFI == AFIIPv4 {
			v4 := p.IP.To4()
			out = append(out, v4[:octets]...)
		} else {
			out = append(out, p.IP.To16()[:octets]...)
		}
	}
	return out
}

func nlriEncodedLen(prefixes []Prefix) int {
	n := 0
	for _, p := range prefixes {
		n += 1 + int((p.PrefixLen+7)/8)
	}
	return n
}

func encodeAttributes(attrs []BGPAttribute) []byte {
	var out []byte
	for _, attr := range attrs {
		ext := len(attr.Value) > 255
		flags := attr.Flags
		if ext {
			flags |= AttrFlagExtLen
		}
		out = append(out, flags, attr.Type)
		if ext {
			out = append(out, byte(len(attr.Value)>>8), byte(len(attr.Value)))
		} else {
			out = append(out, byte(len(attr.Value)))
		}
		out = append(out, attr.Value...)
	}
	return out
}

func encodeMPReach(m *MPReachNLRI) ([]byte, error) {
	if m.AFI != AFIIPv4 && m.AFI != AFIIPv6 {
		return nil, ErrUnsupportedAFI
	}
	buf := make([]byte, 4+len(m.NextHop)+1+nlriEncodedLen(m.Prefixes))
	be.PutUint16(buf[0:2], m.AFI)
	buf[2] = m.SAFI
	buf[3] = byte(len(m.NextHop))
	copy(buf[4:], m.NextHop)
	// Reserved octet immediately follows the variable-length next hop.
	buf[4+len(m.NextHop)] = 0
	copy(buf[5+len(m.NextHop):], encodeNLRI(m.Prefixes))
	return buf, nil
}

func encodeMPUnreach(m *MPUnreachNLRI) []byte {
	buf := make([]byte, 3)
	be.PutUint16(buf[0:2], m.AFI)
	buf[2] = m.SAFI
	buf = append(buf, encodeNLRI(m.Prefixes)...)
	return buf
}

// Attribute helpers for the well-known attributes used by route views.

// AttrOrigin builds an ORIGIN attribute.
func AttrOriginValue(origin uint8) BGPAttribute {
	return BGPAttribute{Flags: AttrFlagTransitive, Type: AttrOrigin, Value: []byte{origin}}
}

// AttrASPathRaw builds an AS_PATH with a pre-encoded segment payload.
func AttrASPathRaw(segments []byte) BGPAttribute {
	return BGPAttribute{Flags: AttrFlagTransitive, Type: AttrASPath, Value: segments}
}

// AttrNextHopValue builds the classic IPv4 NEXT_HOP attribute.
func AttrNextHopValue(ip net.IP) BGPAttribute {
	v4 := ip.To4()
	return BGPAttribute{Flags: AttrFlagTransitive, Type: AttrNextHop, Value: append([]byte(nil), v4...)}
}

// AttrMEDValue builds the MULTI_EXIT_DISC attribute.
func AttrMEDValue(v uint32) BGPAttribute {
	b := make([]byte, 4)
	be.PutUint32(b, v)
	return BGPAttribute{Flags: AttrFlagOptional, Type: AttrMED, Value: b}
}

// AttrLocalPrefValue builds the LOCAL_PREF attribute.
func AttrLocalPrefValue(v uint32) BGPAttribute {
	b := make([]byte, 4)
	be.PutUint32(b, v)
	return BGPAttribute{Flags: AttrFlagTransitive, Type: AttrLocalPref, Value: b}
}

// AttrCommunitiesValue builds the standard COMMUNITY attribute.
func AttrCommunitiesValue(communities ...uint32) BGPAttribute {
	b := make([]byte, 0, 4*len(communities))
	for _, c := range communities {
		b = be.AppendUint32(b, c)
	}
	return BGPAttribute{Flags: AttrFlagOptional | AttrFlagTransitive, Type: AttrCommunities, Value: b}
}
