package bgpsec

import (
	"net/netip"
)

// Well-known path attribute type codes.
const (
	AttrOrigin        uint8 = 1
	AttrASPath        uint8 = 2
	AttrNextHop       uint8 = 3
	AttrMultiExitDisc uint8 = 4
	AttrLocalPref     uint8 = 5
	AttrAtomicAgg     uint8 = 6
	AttrAggregator    uint8 = 7
	AttrCommunities   uint8 = 8
	AttrAS4Path       uint8 = 17
	AttrAS4Aggregator uint8 = 18
	AttrMPReachNLRI   uint8 = 14
	AttrMPUnreachNLRI uint8 = 15
)

// Attribute flag bits of the first attribute header octet.
const (
	FlagOptional       uint8 = 0x80
	FlagTransitive     uint8 = 0x40
	FlagPartial        uint8 = 0x20
	FlagExtendedLength uint8 = 0x10
	flagUnusedMask     uint8 = 0x0f
)

// PathAttributes holds the recognized attributes carried in an UPDATE.
// Boolean Present fields distinguish "absent" from a zero value.
type PathAttributes struct {
	Origin           uint8
	OriginPresent    bool
	ASPath           []ASSegment
	ASPathPresent    bool
	NextHop          netip.Addr
	NextHopPresent   bool
	MED              uint32
	MEDPresent       bool
	LocalPref        uint32
	LocalPrefPresent bool
	AtomicAggregate  bool
	Aggregator       *Aggregator
	Communities      []uint32
	AS4Path          []ASSegment
	AS4PathPresent   bool
	AS4Aggregator    *Aggregator
	MPReach          *MPReachNLRI
	MPUnreach        *MPUnreachNLRI
}

// Aggregator is the AGGREGATOR (RFC 4271) / AS4_AGGREGATOR (RFC 6793) value.
type Aggregator struct {
	ASN     uint32
	Speaker netip.Addr
}

// MPReachNLRI is the MP_REACH_NLRI attribute (RFC 4760).
type MPReachNLRI struct {
	AFI     uint16
	SAFI    uint8
	NextHop netip.Addr
	NLRI    []netip.Prefix
}

// MPUnreachNLRI is the MP_UNREACH_NLRI attribute (RFC 4760).
type MPUnreachNLRI struct {
	AFI  uint16
	SAFI uint8
	NLRI []netip.Prefix
}

// attrSpec captures the mandatory flag pattern of a recognized attribute.
type attrSpec struct {
	optional   bool
	transitive bool
}

// recognizedAttrs maps attribute type codes to their required Optional /
// Transitive flags per RFC 4271, RFC 4760 and RFC 6793.
var recognizedAttrs = map[uint8]attrSpec{
	AttrOrigin:        {optional: false, transitive: true},
	AttrASPath:        {optional: false, transitive: true},
	AttrNextHop:       {optional: false, transitive: true},
	AttrMultiExitDisc: {optional: true, transitive: false},
	AttrLocalPref:     {optional: false, transitive: true},
	AttrAtomicAgg:     {optional: false, transitive: true},
	AttrAggregator:    {optional: true, transitive: true},
	AttrCommunities:   {optional: true, transitive: true},
	AttrAS4Path:       {optional: true, transitive: true},
	AttrAS4Aggregator: {optional: true, transitive: true},
	AttrMPReachNLRI:   {optional: true, transitive: false},
	AttrMPUnreachNLRI: {optional: true, transitive: false},
}

// parseAttributes walks the Total Path Attribute Length area. It never reads
// past attrArea and rejects length overrun, reserved flag bits, duplicated
// single-valued attributes and structurally malformed values.
func parseAttributes(attrArea []byte, cfg *parseConfig) (*PathAttributes, []Notice, error) {
	attrs := &PathAttributes{}
	var notices []Notice
	seen := make(map[uint8]bool)
	pos := 0

	for pos < len(attrArea) {
		if pos+3 > len(attrArea) {
			return nil, nil, ErrTruncatedMessage
		}
		flags := attrArea[pos]
		typeCode := attrArea[pos+1]
		var valueLen int
		headerLen := 3

		if flags&FlagExtendedLength != 0 {
			if pos+4 > len(attrArea) {
				return nil, nil, ErrTruncatedMessage
			}
			valueLen = int(be16(attrArea[pos+2 : pos+4]))
			headerLen = 4
		} else {
			valueLen = int(attrArea[pos+2])
		}

		end := pos + headerLen + valueLen
		if end > len(attrArea) {
			return nil, nil, ErrAttributeOverflow
		}
		value := attrArea[pos+headerLen : end]
		pos = end

		// RFC 7606: the four high bits are defined; low bits must be zero.
		if flags&flagUnusedMask != 0 {
			return nil, nil, ErrMalformedAttribute
		}

		spec, known := recognizedAttrs[typeCode]
		if !known {
			// RFC 4271: unrecognized well-known (non-optional) attributes are
			// a protocol error. Unknown optional attributes are handled by the
			// Partial flag rules and may be safely skipped.
			if flags&FlagOptional == 0 {
				return nil, nil, ErrUnknownAttribute
			}
			notices = append(notices, Notice{Code: "unknown-optional-attr", Attr: typeCode,
				Msg: "unrecognized optional attribute skipped"})
			continue
		}

		if err := checkFlags(typeCode, flags, spec, cfg); err != nil {
			return nil, nil, err
		}

		// RFC 7606: duplicate single-valued attributes force a notification.
		if seen[typeCode] {
			return nil, nil, ErrDuplicateAttribute
		}
		seen[typeCode] = true

		if err := parseAttributeValue(attrs, typeCode, value, cfg, &notices); err != nil {
			return nil, nil, err
		}
	}
	return attrs, notices, nil
}

// checkFlags enforces the Optional/Transitive/Partial rules for a recognized
// attribute. In relaxed mode a mismatch downgrades to a Notice instead of an
// error, except for the well-known duplicate/overflow checks handled above.
func checkFlags(typeCode, flags uint8, spec attrSpec, cfg *parseConfig) error {
	optional := flags&FlagOptional != 0
	transitive := flags&FlagTransitive != 0
	partial := flags&FlagPartial != 0

	mismatch := optional != spec.optional || transitive != spec.transitive
	// The Partial bit is only meaningful for optional transitive attributes;
	// well-known (non-optional) attributes must clear it.
	if !optional && partial {
		mismatch = true
	}
	if !mismatch {
		return nil
	}
	if cfg.relaxedFlags {
		return nil
	}
	return ErrFlagMismatch
}

// parseAttributeValue decodes one recognized attribute value.
func parseAttributeValue(attrs *PathAttributes, typeCode uint8, value []byte,
	cfg *parseConfig, notices *[]Notice) error {
	switch typeCode {
	case AttrOrigin:
		if len(value) != 1 || value[0] > 2 {
			return ErrMalformedAttribute
		}
		attrs.Origin = value[0]
		attrs.OriginPresent = true

	case AttrASPath:
		segments, err := parseASPath(value, cfg.asnWidth)
		if err != nil {
			return err
		}
		attrs.ASPath = segments
		attrs.ASPathPresent = true

	case AttrNextHop:
		if len(value) != 4 {
			return ErrMalformedAttribute
		}
		addr, ok := netip.AddrFromSlice(value)
		if !ok {
			return ErrMalformedAttribute
		}
		attrs.NextHop = addr
		attrs.NextHopPresent = true

	case AttrMultiExitDisc:
		if len(value) != 4 {
			return ErrMalformedAttribute
		}
		attrs.MED = be32(value)
		attrs.MEDPresent = true

	case AttrLocalPref:
		if len(value) != 4 {
			return ErrMalformedAttribute
		}
		attrs.LocalPref = be32(value)
		attrs.LocalPrefPresent = true

	case AttrAtomicAgg:
		if len(value) != 0 {
			return ErrMalformedAttribute
		}
		attrs.AtomicAggregate = true

	case AttrAggregator:
		aggregator, err := parseAggregator(value, cfg.asnWidth)
		if err != nil {
			return err
		}
		attrs.Aggregator = aggregator

	case AttrCommunities:
		if len(value)%4 != 0 {
			return ErrMalformedAttribute
		}
		for i := 0; i < len(value); i += 4 {
			attrs.Communities = append(attrs.Communities, be32(value[i:i+4]))
		}

	case AttrAS4Path:
		segments, err := parseASPath(value, 4)
		if err != nil {
			return err
		}
		attrs.AS4Path = segments
		attrs.AS4PathPresent = true

	case AttrAS4Aggregator:
		aggregator, err := parseAggregator(value, 4)
		if err != nil {
			return err
		}
		attrs.AS4Aggregator = aggregator

	case AttrMPReachNLRI:
		mp, err := parseMPReach(value)
		if err != nil {
			return err
		}
		attrs.MPReach = mp

	case AttrMPUnreachNLRI:
		mp, err := parseMPUnreach(value)
		if err != nil {
			return err
		}
		attrs.MPUnreach = mp

	default:
		// Defensive: unknown types are filtered before reaching this switch.
		*notices = append(*notices, Notice{Code: "unhandled-attr", Attr: typeCode})
	}
	return nil
}

// parseAggregator decodes an AGGREGATOR (2- or 4-octet AS) / AS4_AGGREGATOR.
func parseAggregator(value []byte, width int) (*Aggregator, error) {
	if width == 2 {
		if len(value) != 6 {
			return nil, ErrMalformedAttribute
		}
		speaker, ok := netip.AddrFromSlice(value[2:6])
		if !ok {
			return nil, ErrMalformedAttribute
		}
		return &Aggregator{ASN: uint32(be16(value[:2])), Speaker: speaker}, nil
	}
	if len(value) != 8 {
		return nil, ErrMalformedAttribute
	}
	speaker, ok := netip.AddrFromSlice(value[4:8])
	if !ok {
		return nil, ErrMalformedAttribute
	}
	return &Aggregator{ASN: be32(value[:4]), Speaker: speaker}, nil
}

// parseMPReach decodes MP_REACH_NLRI (RFC 4760), including the
// Length-of-Next-Hop-Address, next hop, reserved zero octet and NLRI.
func parseMPReach(value []byte) (*MPReachNLRI, error) {
	if len(value) < 4 {
		return nil, ErrMalformedAttribute
	}
	afi := be16(value[0:2])
	safi := value[2]
	nhLen := int(value[3])
	pos := 4
	if pos+nhLen+1 > len(value) {
		return nil, ErrMalformedAttribute
	}
	mp := &MPReachNLRI{AFI: afi, SAFI: safi}

	switch afi {
	case 1: // IPv4
		if nhLen != 4 {
			return nil, ErrMalformedAttribute
		}
		addr, ok := netip.AddrFromSlice(value[pos : pos+4])
		if !ok {
			return nil, ErrMalformedAttribute
		}
		mp.NextHop = addr
	case 2: // IPv6
		if nhLen != 16 && nhLen != 32 {
			return nil, ErrMalformedAttribute
		}
		addr, ok := netip.AddrFromSlice(value[pos : pos+16])
		if !ok {
			return nil, ErrMalformedAttribute
		}
		mp.NextHop = addr
	default:
		return nil, ErrMalformedAttribute
	}
	pos += nhLen

	// Reserved octet must be zero.
	if value[pos] != 0 {
		return nil, ErrMalformedAttribute
	}
	pos++

	isV6 := afi == 2
	prefixes, consumed, err := decodePrefixList(value[pos:], isV6)
	if err != nil {
		return nil, err
	}
	if pos+consumed != len(value) {
		return nil, ErrLengthMismatch
	}
	mp.NLRI = prefixes
	return mp, nil
}

// parseMPUnreach decodes MP_UNREACH_NLRI (RFC 4760).
func parseMPUnreach(value []byte) (*MPUnreachNLRI, error) {
	if len(value) < 3 {
		return nil, ErrMalformedAttribute
	}
	afi := be16(value[0:2])
	safi := value[2]
	if afi != 1 && afi != 2 {
		return nil, ErrMalformedAttribute
	}
	prefixes, consumed, err := decodePrefixList(value[3:], afi == 2)
	if err != nil {
		return nil, err
	}
	if 3+consumed != len(value) {
		return nil, ErrLengthMismatch
	}
	return &MPUnreachNLRI{AFI: afi, SAFI: safi, NLRI: prefixes}, nil
}
