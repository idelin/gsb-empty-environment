package bgpsec

import (
	"encoding/binary"
	"net"
)

const (
	bgpMarkerLen   = 16
	bgpHeaderLen   = 19 // marker(16) + length(2) + type(1)
	bgpTypeUpdate  = 2
	defaultASNSize = 4 // BGPsec always uses 4-octet AS numbers
)

// PathAttribute is one raw BGP path attribute.
type PathAttribute struct {
	Flags          byte
	TypeCode       byte
	ExtendedLength bool
	Value          []byte
}

// ASPathSegment is one AS_PATH segment (RFC 4271 §5.1.2).
type ASPathSegment struct {
	// Type is 1=AS_SET, 2=AS_SEQUENCE, 3=AS_CONFED_SEQUENCE, 4=AS_CONFED_SET.
	Type byte
	ASNs []uint32
}

// ASPath is a decoded traditional AS_PATH attribute.
type ASPath struct {
	ASNSize  int
	Segments []ASPathSegment
}

// Origin returns the rightmost ASN in the path (the route origin).
func (p *ASPath) Origin() uint32 {
	if p == nil {
		return 0
	}
	for i := len(p.Segments) - 1; i >= 0; i-- {
		segs := p.Segments[i].ASNs
		if len(segs) > 0 {
			return segs[len(segs)-1]
		}
	}
	return 0
}

// MPReach is a decoded MP_REACH_NLRI attribute (RFC 4760).
type MPReach struct {
	AFI      uint16
	SAFI     uint8
	NextHop  []byte
	Prefixes []Prefix
}

// Update is a parsed BGP-4 UPDATE message.
type Update struct {
	// Raw is the exact message bytes passed to ParseUpdate.
	Raw []byte
	// Marker is the 16-octet BGP marker.
	Marker [bgpMarkerLen]byte
	// Length is the BGP message length field.
	Length uint16

	Withdrawn  []Prefix
	Attributes []PathAttribute
	// NLRI holds the legacy IPv4 NLRI carried in the UPDATE body.
	NLRI []Prefix

	ASPath  *ASPath
	MPReach *MPReach
	BGPsec  *BGPsecPath

	// Announced is the effective announced prefix set: MP_REACH_NLRI prefixes
	// when present, otherwise the legacy UPDATE-body NLRI (IPv4 unicast).
	Announced []Prefix

	HasASPath bool
	HasBGPsec bool
}

// ParseUpdate parses one raw BGP-4 UPDATE message frame. It is bounds-safe and
// returns a *RejectError with CodeParseUpdate on malformed framing.
func ParseUpdate(raw []byte) (*Update, error) {
	u := &Update{Raw: append([]byte(nil), raw...)}
	if len(raw) < bgpHeaderLen {
		return u, rejectf(CodeParseUpdate, "UPDATE frame too short: %d bytes", len(raw))
	}
	copy(u.Marker[:], raw[:bgpMarkerLen])
	for i, b := range u.Marker {
		if b != 0xFF {
			return u, rejectf(CodeParseUpdate, "invalid BGP marker at byte %d (want 0xFF)", i)
		}
	}
	u.Length = binary.BigEndian.Uint16(raw[16:18])
	if u.Length < bgpHeaderLen {
		return u, rejectf(CodeParseUpdate, "BGP Length %d smaller than header %d", u.Length, bgpHeaderLen)
	}
	if int(u.Length) > len(raw) {
		return u, rejectf(CodeParseUpdate, "BGP Length %d exceeds available %d bytes", u.Length, len(raw))
	}
	msg := raw[:u.Length]
	if msg[18] != bgpTypeUpdate {
		return u, rejectf(CodeParseUpdate, "BGP message type %d is not UPDATE (2)", msg[18])
	}

	off := bgpHeaderLen
	withdrawnLen := int(binary.BigEndian.Uint16(msg[off : off+2]))
	off += 2
	if off+withdrawnLen > len(msg) {
		return u, rejectf(CodeParseUpdate, "Withdrawn Routes length %d overruns message", withdrawnLen)
	}
	// Withdrawn Routes use the IPv4 NLRI prefix encoding (MP withdrawals for
	// other families use MP_UNREACH_NLRI).
	withdrawn, err := parsePrefixes(AFIIPv4, SAFIUnicast, msg[off:off+withdrawnLen])
	if err != nil {
		return u, err
	}
	u.Withdrawn = withdrawn
	off += withdrawnLen

	attrLen := int(binary.BigEndian.Uint16(msg[off : off+2]))
	off += 2
	attrEnd := off + attrLen
	if attrEnd > len(msg) {
		return u, rejectf(CodeParseUpdate, "Total Path Attribute Length %d overruns message", attrLen)
	}

	for off < attrEnd {
		if attrEnd-off < 2 {
			return u, rejectf(CodeParseUpdate, "truncated path attribute header")
		}
		flags := msg[off]
		typeCode := msg[off+1]
		off += 2
		var valueLen int
		extended := flags&AttrFlagExtendedLength != 0
		if extended {
			if off+2 > attrEnd {
				return u, rejectf(CodeParseUpdate, "truncated extended attribute length")
			}
			valueLen = int(binary.BigEndian.Uint16(msg[off : off+2]))
			off += 2
		} else {
			if off >= attrEnd {
				return u, rejectf(CodeParseUpdate, "truncated attribute length")
			}
			valueLen = int(msg[off])
			off++
		}
		if off+valueLen > attrEnd {
			return u, rejectf(CodeParseUpdate, "attribute type %d length %d overruns attribute region", typeCode, valueLen)
		}
		value := msg[off : off+valueLen]
		attr := PathAttribute{Flags: flags, TypeCode: typeCode, ExtendedLength: extended, Value: value}
		u.Attributes = append(u.Attributes, attr)

		switch typeCode {
		case AttrTypeASPath:
			ap, perr := ParseASPath(value, defaultASNSize)
			if perr != nil {
				return u, perr
			}
			u.ASPath = ap
			u.HasASPath = true
		case AttrTypeMPReachNLRI:
			mp, perr := ParseMPReach(value)
			if perr != nil {
				return u, perr
			}
			u.MPReach = mp
		case AttrTypeBGPsecPath:
			bp, perr := ParseBGPsecPath(value)
			if perr != nil {
				return u, perr
			}
			u.BGPsec = bp
			u.HasBGPsec = true
		}
		off += valueLen
	}
	if off != attrEnd {
		return u, rejectf(CodeParseUpdate, "attribute parsing ended at %d, expected %d", off, attrEnd)
	}

	legacyNLRI := msg[attrEnd:]
	nlri, err := parsePrefixes(AFIIPv4, SAFIUnicast, legacyNLRI)
	if err != nil {
		return u, err
	}
	u.NLRI = nlri

	if u.MPReach != nil && len(u.MPReach.Prefixes) > 0 {
		u.Announced = u.MPReach.Prefixes
	} else {
		u.Announced = u.NLRI
	}
	return u, nil
}

// ParseBGPUpdate is an alias for ParseUpdate with the domain-oriented name.
func ParseBGPUpdate(raw []byte) (*Update, error) { return ParseUpdate(raw) }

// ParseASPath decodes an AS_PATH value. asnSize is 4 for BGPsec-era sessions
// (RFC 6793 4-octet ASNs); pass 2 only for legacy 2-octet captures.
func ParseASPath(value []byte, asnSize int) (*ASPath, error) {
	if asnSize != 2 && asnSize != 4 {
		return nil, rejectf(CodeParseUpdate, "unsupported ASN size %d", asnSize)
	}
	p := &ASPath{ASNSize: asnSize}
	pos := 0
	for pos < len(value) {
		if len(value)-pos < 2 {
			return nil, rejectf(CodeParseUpdate, "truncated AS_PATH segment header")
		}
		segType := value[pos]
		count := int(value[pos+1])
		pos += 2
		switch segType {
		case 1, 2, 3, 4:
		default:
			return nil, rejectf(CodeParseUpdate, "unknown AS_PATH segment type %d", segType)
		}
		need := count * asnSize
		if pos+need > len(value) {
			return nil, rejectf(CodeParseUpdate, "AS_PATH segment type %d declares %d ASNs but value has %d bytes", segType, count, len(value)-pos)
		}
		seg := ASPathSegment{Type: segType, ASNs: make([]uint32, count)}
		for i := 0; i < count; i++ {
			if asnSize == 4 {
				seg.ASNs[i] = binary.BigEndian.Uint32(value[pos : pos+4])
			} else {
				seg.ASNs[i] = uint32(binary.BigEndian.Uint16(value[pos : pos+2]))
			}
			pos += asnSize
		}
		p.Segments = append(p.Segments, seg)
	}
	return p, nil
}

// ParseMPReach decodes an MP_REACH_NLRI attribute value (RFC 4760 §3).
func ParseMPReach(value []byte) (*MPReach, error) {
	if len(value) < 4 {
		return nil, rejectf(CodeParseUpdate, "MP_REACH_NLRI value too short")
	}
	mp := &MPReach{
		AFI:  binary.BigEndian.Uint16(value[0:2]),
		SAFI: value[2],
	}
	nhLen := int(value[3])
	pos := 4
	if mp.AFI != AFIIPv4 && mp.AFI != AFIIPv6 {
		return nil, rejectf(CodeParseUpdate, "MP_REACH AFI %d not supported", mp.AFI)
	}
	if nhLen == 0 || pos+nhLen+1 > len(value) {
		return nil, rejectf(CodeParseUpdate, "MP_REACH next-hop length %d invalid", nhLen)
	}
	mp.NextHop = append([]byte(nil), value[pos:pos+nhLen]...)
	pos += nhLen
	// Reserved octet.
	pos++
	prefixes, err := parsePrefixes(mp.AFI, mp.SAFI, value[pos:])
	if err != nil {
		return nil, err
	}
	mp.Prefixes = prefixes
	return mp, nil
}

// EncodeMPReach builds an MP_REACH_NLRI attribute value for one or more prefixes.
func EncodeMPReach(afi uint16, safi uint8, nextHop net.IP, prefixes []Prefix) []byte {
	nh := nextHop
	if len(nh) == 0 {
		if afi == AFIIPv6 {
			nh = net.ParseIP("2001:db8::1").To16()
		} else {
			nh = net.ParseIP("198.51.100.1").To4()
		}
	}
	var out []byte
	var afiBuf [2]byte
	binary.BigEndian.PutUint16(afiBuf[:], afi)
	out = append(out, afiBuf[:]...)
	out = append(out, safi, byte(len(nh)))
	out = append(out, nh...)
	out = append(out, 0) // reserved
	for _, p := range prefixes {
		out = append(out, p.Encoding()...)
	}
	return out
}
