package bmp

import "net"

// BGP message type codes (RFC 4271 section 4.1).
const (
	BGPTypeOpen         uint8 = 1
	BGPTypeUpdate       uint8 = 2
	BGPTypeNotification uint8 = 3
	BGPTypeKeepalive    uint8 = 4
)

// BGPHeaderLen is the fixed common header length of every BGP message.
const BGPHeaderLen = 19

const (
	AFIIPv4 uint16 = 1
	AFIIPv6 uint16 = 2
)

const (
	SAFIUnicast uint8 = 1
)

// Well-known BGP path attribute type codes.
const (
	AttrOrigin        uint8 = 1
	AttrASPath        uint8 = 2
	AttrNextHop       uint8 = 3
	AttrMED           uint8 = 4
	AttrLocalPref     uint8 = 5
	AttrAtomicAgg     uint8 = 6
	AttrAggregator    uint8 = 7
	AttrCommunities   uint8 = 8
	AttrMPReachNLRI   uint8 = 14
	AttrMPUnreachNLRI uint8 = 15
)

// BGP attribute flag bits.
const (
	AttrFlagOptional   uint8 = 0x80
	AttrFlagTransitive uint8 = 0x40
	AttrFlagPartial    uint8 = 0x20
	AttrFlagExtLen     uint8 = 0x10
)

var bgpMarker = [16]byte{0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff,
	0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff}

// BGPMessage is a raw or decoded BGP message embedded in BMP.
type BGPMessage struct {
	Type   uint8
	Open   *OpenMessage   // populated for Type == BGPTypeOpen
	Update *UpdateMessage // populated for Type == BGPTypeUpdate
	Raw    []byte         // full BGP message bytes
}

// OpenMessage holds the decoded fields of a BGP OPEN (RFC 4271 section 4.2).
type OpenMessage struct {
	Version    uint8
	AS         uint16
	HoldTime   uint16
	Identifier uint32
	OptParams  []byte
}

// Prefix is an AFI-tagged IP prefix carried in NLRI fields.
type Prefix struct {
	AFI       uint16
	IP        net.IP
	PrefixLen uint8
}

// MPReachNLRI is the decoded MP_REACH_NLRI attribute (RFC 4760).
type MPReachNLRI struct {
	AFI      uint16
	SAFI     uint8
	NextHop  []byte
	Prefixes []Prefix
}

// MPUnreachNLRI is the decoded MP_UNREACH_NLRI attribute (RFC 4760).
type MPUnreachNLRI struct {
	AFI      uint16
	SAFI     uint8
	Prefixes []Prefix
}

// BGPAttribute is a decoded path attribute.
type BGPAttribute struct {
	Flags uint8
	Type  uint8
	Value []byte
}

// UpdateMessage is a decoded BGP UPDATE message.
type UpdateMessage struct {
	Withdrawn []Prefix
	Attrs     []BGPAttribute
	NLRI      []Prefix
	MPReach   *MPReachNLRI
	MPUnreach *MPUnreachNLRI
}

func decodeBGPMessage(b []byte) (*BGPMessage, error) {
	if len(b) < BGPHeaderLen {
		return nil, ErrTruncated
	}
	for i := 0; i < 16; i++ {
		if b[i] != bgpMarker[i] {
			return nil, ErrInvalidBGP
		}
	}
	length := int(be.Uint16(b[16:18]))
	if length < BGPHeaderLen || length > len(b) {
		return nil, ErrInvalidBGP
	}
	msg := &BGPMessage{Type: b[18], Raw: append([]byte(nil), b[:length]...)}
	body := b[BGPHeaderLen:length]
	switch msg.Type {
	case BGPTypeOpen:
		open, err := decodeBGPOpen(body)
		if err != nil {
			return nil, err
		}
		msg.Open = open
	case BGPTypeUpdate:
		update, err := decodeBGPUpdate(body)
		if err != nil {
			return nil, err
		}
		msg.Update = update
	case BGPTypeNotification, BGPTypeKeepalive:
		// Payload is retained raw; BMP only requires the type here.
	default:
		return nil, ErrInvalidBGPType
	}
	return msg, nil
}

func decodeBGPOpen(b []byte) (*OpenMessage, error) {
	if len(b) < 10 {
		return nil, ErrTruncated
	}
	if b[0] != 4 {
		return nil, ErrInvalidBGP
	}
	optLen := int(b[9])
	if 10+optLen != len(b) {
		return nil, ErrLength
	}
	return &OpenMessage{
		Version:    b[0],
		AS:         be.Uint16(b[1:3]),
		HoldTime:   be.Uint16(b[3:5]),
		Identifier: be.Uint32(b[5:9]),
		OptParams:  append([]byte(nil), b[10:]...),
	}, nil
}

func decodeBGPUpdate(b []byte) (*UpdateMessage, error) {
	u := &UpdateMessage{}
	if len(b) < 2 {
		return nil, ErrTruncated
	}
	wdLen := int(be.Uint16(b[0:2]))
	if 2+wdLen > len(b) {
		return nil, ErrTruncated
	}
	var err error
	u.Withdrawn, err = decodeNLRI(b[2:2+wdLen], AFIIPv4)
	if err != nil {
		return nil, err
	}
	rest := b[2+wdLen:]
	if len(rest) < 2 {
		return nil, ErrTruncated
	}
	attrLen := int(be.Uint16(rest[0:2]))
	rest = rest[2:]
	if attrLen > len(rest) {
		return nil, ErrTruncated
	}
	u.Attrs, err = decodeAttributes(rest[:attrLen])
	if err != nil {
		return nil, err
	}
	u.NLRI, err = decodeNLRI(rest[attrLen:], AFIIPv4)
	if err != nil {
		return nil, err
	}
	for _, attr := range u.Attrs {
		switch attr.Type {
		case AttrMPReachNLRI:
			if u.MPReach != nil {
				return nil, ErrInvalidBGP
			}
			u.MPReach, err = decodeMPReach(attr.Value)
			if err != nil {
				return nil, err
			}
		case AttrMPUnreachNLRI:
			if u.MPUnreach != nil {
				return nil, ErrInvalidBGP
			}
			u.MPUnreach, err = decodeMPUnreach(attr.Value)
			if err != nil {
				return nil, err
			}
		}
	}
	return u, nil
}

func decodeAttributes(b []byte) ([]BGPAttribute, error) {
	var attrs []BGPAttribute
	for len(b) > 0 {
		if len(b) < 3 {
			return nil, ErrTruncated
		}
		attr := BGPAttribute{Flags: b[0], Type: b[1]}
		var l int
		if attr.Flags&AttrFlagExtLen != 0 {
			if len(b) < 4 {
				return nil, ErrTruncated
			}
			l = int(be.Uint16(b[2:4]))
			b = b[4:]
		} else {
			l = int(b[2])
			b = b[3:]
		}
		if l > len(b) {
			return nil, ErrTruncated
		}
		attr.Value = append([]byte(nil), b[:l]...)
		attrs = append(attrs, attr)
		b = b[l:]
	}
	return attrs, nil
}

func decodeMPReach(b []byte) (*MPReachNLRI, error) {
	if len(b) < 5 {
		return nil, ErrTruncated
	}
	m := &MPReachNLRI{
		AFI:  be.Uint16(b[0:2]),
		SAFI: b[2],
	}
	nhLen := int(b[3])
	if 4+nhLen+1 > len(b) {
		return nil, ErrTruncated
	}
	m.NextHop = append([]byte(nil), b[4:4+nhLen]...)
	// AFI(2) + SAFI(1) + NextHopLen(1) + NextHop + reserved(1).
	nlriStart := 4 + nhLen + 1
	var err error
	m.Prefixes, err = decodeNLRI(b[nlriStart:], m.AFI)
	if err != nil {
		return nil, err
	}
	return m, nil
}

func decodeMPUnreach(b []byte) (*MPUnreachNLRI, error) {
	if len(b) < 3 {
		return nil, ErrTruncated
	}
	m := &MPUnreachNLRI{
		AFI:  be.Uint16(b[0:2]),
		SAFI: b[2],
	}
	var err error
	m.Prefixes, err = decodeNLRI(b[3:], m.AFI)
	if err != nil {
		return nil, err
	}
	return m, nil
}

func decodeNLRI(b []byte, afi uint16) ([]Prefix, error) {
	var maxBits int
	switch afi {
	case AFIIPv4:
		maxBits = 32
	case AFIIPv6:
		maxBits = 128
	default:
		return nil, ErrUnsupportedAFI
	}
	var out []Prefix
	for len(b) > 0 {
		bits := int(b[0])
		if bits > maxBits {
			return nil, ErrInvalidBGP
		}
		octets := (bits + 7) / 8
		if 1+octets > len(b) {
			return nil, ErrTruncated
		}
		raw := make([]byte, maxBits/8)
		copy(raw, b[1:1+octets])
		var ip net.IP
		if afi == AFIIPv4 {
			ip = net.IPv4(raw[0], raw[1], raw[2], raw[3]).To4()
		} else {
			ip = net.IP(raw)
		}
		out = append(out, Prefix{AFI: afi, IP: ip, PrefixLen: uint8(bits)})
		b = b[1+octets:]
	}
	return out, nil
}

// IsEndOfRIB reports whether the UPDATE is an End-of-RIB marker (RFC 4724),
// including the MP-BGP variant from RFC 4760.
func (u *UpdateMessage) IsEndOfRIB() (EoRKey, bool) {
	if len(u.Withdrawn) == 0 && len(u.Attrs) == 0 && len(u.NLRI) == 0 &&
		u.MPReach == nil && u.MPUnreach == nil {
		return EoRKey{AFI: AFIIPv4, SAFI: SAFIUnicast}, true
	}
	if u.MPUnreach != nil && len(u.MPUnreach.Prefixes) == 0 &&
		len(u.Withdrawn) == 0 && len(u.NLRI) == 0 && len(u.Attrs) == 1 {
		return EoRKey{AFI: u.MPUnreach.AFI, SAFI: u.MPUnreach.SAFI}, true
	}
	return EoRKey{}, false
}

// Attribute returns the first attribute with the given type code, if present.
func (u *UpdateMessage) Attribute(typ uint8) (BGPAttribute, bool) {
	for _, attr := range u.Attrs {
		if attr.Type == typ {
			return attr, true
		}
	}
	return BGPAttribute{}, false
}

// LocalPref returns the LOCAL_PREF value (4 octets, big endian).
func (u *UpdateMessage) LocalPref() (uint32, bool) {
	attr, ok := u.Attribute(AttrLocalPref)
	if !ok || len(attr.Value) != 4 {
		return 0, false
	}
	return be.Uint32(attr.Value), true
}

// MED returns the MULTI_EXIT_DISC value (4 octets, big endian).
func (u *UpdateMessage) MED() (uint32, bool) {
	attr, ok := u.Attribute(AttrMED)
	if !ok || len(attr.Value) != 4 {
		return 0, false
	}
	return be.Uint32(attr.Value), true
}

// Communities returns the standard BGP communities (4 octets each).
func (u *UpdateMessage) Communities() ([]uint32, bool) {
	attr, ok := u.Attribute(AttrCommunities)
	if !ok || len(attr.Value)%4 != 0 {
		return nil, false
	}
	out := make([]uint32, 0, len(attr.Value)/4)
	for i := 0; i < len(attr.Value); i += 4 {
		out = append(out, be.Uint32(attr.Value[i:i+4]))
	}
	return out, true
}

// NextHop returns the resolved next hop, preferring MP_REACH_NLRI.
func (u *UpdateMessage) NextHop() (net.IP, bool) {
	if u.MPReach != nil && len(u.MPReach.NextHop) > 0 {
		switch u.MPReach.AFI {
		case AFIIPv4:
			if len(u.MPReach.NextHop) >= 4 {
				return net.IP(u.MPReach.NextHop[:4]).To4(), true
			}
		case AFIIPv6:
			if len(u.MPReach.NextHop) >= 16 {
				return net.IP(u.MPReach.NextHop[:16]), true
			}
		}
	}
	attr, ok := u.Attribute(AttrNextHop)
	if !ok || len(attr.Value) != 4 {
		return nil, false
	}
	return net.IP(attr.Value).To4(), true
}
