package bgp

import (
	"encoding/binary"
	"errors"
	"fmt"
	"net/netip"
)

// BGP path attribute flag bits.
const (
	AttrOptional       AttributeFlags = 0x80
	AttrTransitive     AttributeFlags = 0x40
	AttrPartial        AttributeFlags = 0x20
	AttrExtendedLength AttributeFlags = 0x10
)

// Well-known and optional path attribute type codes used by this package.
const (
	AttrOrigin          uint8 = 1
	AttrASPath          uint8 = 2
	AttrNextHop         uint8 = 3
	AttrMED             uint8 = 4
	AttrLocalPref       uint8 = 5
	AttrAtomicAggregate uint8 = 6
	AttrAggregator      uint8 = 7
	AttrOriginatorID    uint8 = 9
	AttrClusterList     uint8 = 10
	AttrAS4Path         uint8 = 17
	AttrAS4Aggregator   uint8 = 18
)

const (
	// AS_TRANS is the two-octet AS number reserved by RFC 6793.
	AS_TRANS uint32 = 23456

	// BGPUpdateType is the BGP message type for UPDATE.
	BGPUpdateType uint8 = 2
	// BGPHeaderLength is the length of a BGP message header.
	BGPHeaderLength = 19
)

var (
	// ErrMalformedUpdate indicates that an UPDATE is not structurally valid.
	ErrMalformedUpdate = errors.New("bgp: malformed UPDATE")
	// ErrMalformedAttribute indicates an invalid path attribute.
	ErrMalformedAttribute = errors.New("bgp: malformed path attribute")
	// ErrInvalidNLRI indicates an invalid prefix or ADD-PATH encoding.
	ErrInvalidNLRI = errors.New("bgp: invalid NLRI")
)

// AttributeFlags is the one-octet path attribute flags field.
type AttributeFlags uint8

// Optional reports whether the optional bit is set.
func (f AttributeFlags) Optional() bool { return f&AttrOptional != 0 }

// Transitive reports whether the transitive bit is set.
func (f AttributeFlags) Transitive() bool { return f&AttrTransitive != 0 }

// Partial reports whether the partial bit is set.
func (f AttributeFlags) Partial() bool { return f&AttrPartial != 0 }

// ExtendedLength reports whether the extended-length bit is set.
func (f AttributeFlags) ExtendedLength() bool { return f&AttrExtendedLength != 0 }

// PathAttribute is an uninterpreted BGP path attribute. Value is the raw
// attribute payload, without the flags, type code, or length fields.
type PathAttribute struct {
	Flags    AttributeFlags
	TypeCode uint8
	Value    []byte
}

// MarshalBinary encodes the attribute, including its flags, type, and length.
func (a PathAttribute) MarshalBinary() ([]byte, error) {
	if a.Flags&^(AttrOptional|AttrTransitive|AttrPartial|AttrExtendedLength) != 0 {
		return nil, fmt.Errorf("%w: reserved flag bits set in 0x%02x", ErrMalformedAttribute, byte(a.Flags))
	}
	if a.TypeCode == 0 {
		return nil, fmt.Errorf("%w: path attribute type zero", ErrMalformedAttribute)
	}
	if len(a.Value) > 0xffff {
		return nil, fmt.Errorf("%w: value for type %d is too long", ErrMalformedAttribute, a.TypeCode)
	}

	flags := a.Flags
	if len(a.Value) > 0xff {
		flags |= AttrExtendedLength
	}

	headerLen := 3
	if flags.ExtendedLength() {
		headerLen = 4
	}
	out := make([]byte, headerLen+len(a.Value))
	out[0] = byte(flags)
	out[1] = a.TypeCode
	if flags.ExtendedLength() {
		binary.BigEndian.PutUint16(out[2:4], uint16(len(a.Value)))
	} else {
		out[2] = byte(len(a.Value))
	}
	copy(out[headerLen:], a.Value)
	return out, nil
}

// NLRI is one prefix advertisement or withdrawal. PathID is serialized before
// the prefix length only when the corresponding ADD-PATH direction was
// negotiated for the session.
type NLRI struct {
	Prefix netip.Prefix
	PathID uint32
}

// AddPathConfig controls RFC 7911 path identifiers independently for the
// withdrawn-routes and reachable-NLRI portions of an UPDATE.
type AddPathConfig struct {
	// Withdrawn enables a PathID before every Withdrawn Routes entry.
	Withdrawn bool
	// NLRI enables a PathID before every reachable NLRI entry.
	NLRI bool
}

// AddPathBoth returns an ADD-PATH configuration with both directions enabled.
func AddPathBoth(enabled bool) AddPathConfig {
	return AddPathConfig{Withdrawn: enabled, NLRI: enabled}
}

// Update is the payload of a BGP-4 UPDATE message, excluding the 19-octet BGP
// message header.
type Update struct {
	WithdrawnRoutes []NLRI
	PathAttributes  []PathAttribute
	NLRI            []NLRI
}

// MarshalBinary encodes an UPDATE body without ADD-PATH path identifiers.
func (u *Update) MarshalBinary() ([]byte, error) {
	return u.MarshalBinaryWithOptions(AddPathConfig{})
}

// MarshalBinaryWithOptions encodes an UPDATE body using opts.
func (u *Update) MarshalBinaryWithOptions(opts AddPathConfig) ([]byte, error) {
	if u == nil {
		return nil, fmt.Errorf("%w: nil update", ErrMalformedUpdate)
	}

	withdrawn, err := appendNLRIList(nil, u.WithdrawnRoutes, opts.Withdrawn)
	if err != nil {
		return nil, fmt.Errorf("%w: withdrawn routes: %v", ErrMalformedUpdate, err)
	}
	if len(withdrawn) > 0xffff {
		return nil, fmt.Errorf("%w: withdrawn-routes length exceeds 65535", ErrMalformedUpdate)
	}

	attributes, err := appendPathAttributes(nil, u.PathAttributes)
	if err != nil {
		return nil, err
	}
	if len(attributes) > 0xffff {
		return nil, fmt.Errorf("%w: path-attributes length exceeds 65535", ErrMalformedUpdate)
	}

	nlri, err := appendNLRIList(nil, u.NLRI, opts.NLRI)
	if err != nil {
		return nil, fmt.Errorf("%w: NLRI: %v", ErrMalformedUpdate, err)
	}

	total := 2 + len(withdrawn) + 2 + len(attributes) + len(nlri)
	if total > 0xffff {
		return nil, fmt.Errorf("%w: UPDATE body length exceeds 65535", ErrMalformedUpdate)
	}
	out := make([]byte, 0, total)
	var length [2]byte
	binary.BigEndian.PutUint16(length[:], uint16(len(withdrawn)))
	out = append(out, length[:]...)
	out = append(out, withdrawn...)
	binary.BigEndian.PutUint16(length[:], uint16(len(attributes)))
	out = append(out, length[:]...)
	out = append(out, attributes...)
	out = append(out, nlri...)
	return out, nil
}

// MarshalMessage encodes a complete BGP UPDATE message, including the BGP
// marker, length, and type.
func (u *Update) MarshalMessage(opts AddPathConfig) ([]byte, error) {
	body, err := u.MarshalBinaryWithOptions(opts)
	if err != nil {
		return nil, err
	}
	messageLen := BGPHeaderLength + len(body)
	if messageLen > 0xffff {
		return nil, fmt.Errorf("%w: BGP message length exceeds 65535", ErrMalformedUpdate)
	}
	out := make([]byte, BGPHeaderLength, messageLen)
	for i := 0; i < 16; i++ {
		out[i] = 0xff
	}
	binary.BigEndian.PutUint16(out[16:18], uint16(messageLen))
	out[18] = BGPUpdateType
	return append(out, body...), nil
}

// UnmarshalBinary decodes an UPDATE body without ADD-PATH path identifiers.
// The receiver is modified only if the whole body is valid.
func (u *Update) UnmarshalBinary(data []byte) error {
	return u.UnmarshalBinaryWithOptions(data, AddPathConfig{})
}

// UnmarshalBinaryWithOptions decodes an UPDATE body using opts. The receiver
// is modified only if the whole body is valid.
func (u *Update) UnmarshalBinaryWithOptions(data []byte, opts AddPathConfig) error {
	if u == nil {
		return fmt.Errorf("%w: nil receiver", ErrMalformedUpdate)
	}

	withdrawn, attrs, reachable, err := decodeUpdateBody(data, opts)
	if err != nil {
		return err
	}
	u.WithdrawnRoutes = withdrawn
	u.PathAttributes = attrs
	u.NLRI = reachable
	return nil
}

// UnmarshalMessage decodes a complete BGP UPDATE message.
func (u *Update) UnmarshalMessage(data []byte, opts AddPathConfig) error {
	if len(data) < BGPHeaderLength {
		return fmt.Errorf("%w: short BGP header", ErrMalformedUpdate)
	}
	for i := 0; i < 16; i++ {
		if data[i] != 0xff {
			return fmt.Errorf("%w: incorrect BGP marker", ErrMalformedUpdate)
		}
	}
	msgLen := int(binary.BigEndian.Uint16(data[16:18]))
	if msgLen != len(data) {
		return fmt.Errorf("%w: BGP length field %d does not match %d bytes", ErrMalformedUpdate, msgLen, len(data))
	}
	if data[18] != BGPUpdateType {
		return fmt.Errorf("%w: BGP message type %d is not UPDATE", ErrMalformedUpdate, data[18])
	}
	return u.UnmarshalBinaryWithOptions(data[BGPHeaderLength:], opts)
}

// EncodeUpdate is the functional form of Update.MarshalBinaryWithOptions.
func EncodeUpdate(u *Update, opts AddPathConfig) ([]byte, error) {
	return u.MarshalBinaryWithOptions(opts)
}

// DecodeUpdate is the functional form of Update.UnmarshalBinaryWithOptions.
func DecodeUpdate(data []byte, opts AddPathConfig) (*Update, error) {
	u := new(Update)
	if err := u.UnmarshalBinaryWithOptions(data, opts); err != nil {
		return nil, err
	}
	return u, nil
}

// MarshalUpdateMessage encodes a complete BGP UPDATE message.
func MarshalUpdateMessage(u *Update, opts AddPathConfig) ([]byte, error) {
	return u.MarshalMessage(opts)
}

// UnmarshalUpdateMessage decodes a complete BGP UPDATE message.
func UnmarshalUpdateMessage(data []byte, opts AddPathConfig) (*Update, error) {
	u := new(Update)
	if err := u.UnmarshalMessage(data, opts); err != nil {
		return nil, err
	}
	return u, nil
}

// ParseAttributes parses the known path attributes in this UPDATE. Unknown
// attributes remain available in Attributes.Raw.
func (u *Update) ParseAttributes() (*Attributes, error) {
	if u == nil {
		return nil, fmt.Errorf("%w: nil update", ErrMalformedUpdate)
	}
	return ParseAttributes(u.PathAttributes)
}

func appendPathAttributes(dst []byte, attrs []PathAttribute) ([]byte, error) {
	for i, attr := range attrs {
		encoded, err := attr.MarshalBinary()
		if err != nil {
			return nil, fmt.Errorf("path attribute %d: %w", i, err)
		}
		dst = append(dst, encoded...)
	}
	return dst, nil
}

func appendNLRIList(dst []byte, nlris []NLRI, addPath bool) ([]byte, error) {
	for i, nlri := range nlris {
		encoded, err := appendOneNLRI(dst, nlri, addPath)
		if err != nil {
			return nil, fmt.Errorf("entry %d: %w", i, err)
		}
		dst = encoded
	}
	return dst, nil
}

func appendOneNLRI(dst []byte, nlri NLRI, addPath bool) ([]byte, error) {
	if !addPath && nlri.PathID != 0 {
		return nil, fmt.Errorf("%w: non-zero path ID without ADD-PATH", ErrInvalidNLRI)
	}
	prefix := nlri.Prefix
	if !prefix.IsValid() {
		return nil, fmt.Errorf("%w: invalid prefix", ErrInvalidNLRI)
	}
	addr := prefix.Addr()
	if addr.Is4In6() {
		addr = addr.Unmap()
	}
	if !addr.Is4() {
		return nil, fmt.Errorf("%w: base BGP-4 NLRI requires IPv4", ErrInvalidNLRI)
	}
	bits := prefix.Bits()
	if bits < 0 || bits > 32 {
		return nil, fmt.Errorf("%w: IPv4 prefix length %d", ErrInvalidNLRI, bits)
	}

	if addPath {
		var pathID [4]byte
		binary.BigEndian.PutUint32(pathID[:], nlri.PathID)
		dst = append(dst, pathID[:]...)
	}
	dst = append(dst, byte(bits))
	octets := (bits + 7) / 8
	raw := addr.As4()
	start := len(dst)
	dst = append(dst, raw[:octets]...)
	if bits%8 != 0 {
		dst[start+octets-1] &= byte(0xff << (8 - bits%8))
	}
	return dst, nil
}

func decodeUpdateBody(data []byte, opts AddPathConfig) ([]NLRI, []PathAttribute, []NLRI, error) {
	if len(data) < 2 {
		return nil, nil, nil, fmt.Errorf("%w: missing withdrawn-routes length", ErrMalformedUpdate)
	}
	withdrawnLen := int(binary.BigEndian.Uint16(data[:2]))
	offset := 2
	if withdrawnLen > len(data)-offset {
		return nil, nil, nil, fmt.Errorf("%w: withdrawn-routes length %d exceeds body", ErrMalformedUpdate, withdrawnLen)
	}
	withdrawn, err := decodeNLRIList(data[offset:offset+withdrawnLen], opts.Withdrawn, "withdrawn route")
	if err != nil {
		return nil, nil, nil, err
	}
	offset += withdrawnLen

	if len(data)-offset < 2 {
		return nil, nil, nil, fmt.Errorf("%w: missing path-attributes length", ErrMalformedUpdate)
	}
	attrsLen := int(binary.BigEndian.Uint16(data[offset : offset+2]))
	offset += 2
	if attrsLen > len(data)-offset {
		return nil, nil, nil, fmt.Errorf("%w: path-attributes length %d exceeds body", ErrMalformedUpdate, attrsLen)
	}
	attrs, err := decodePathAttributes(data[offset : offset+attrsLen])
	if err != nil {
		return nil, nil, nil, err
	}
	offset += attrsLen

	reachable, err := decodeNLRIList(data[offset:], opts.NLRI, "NLRI")
	if err != nil {
		return nil, nil, nil, err
	}
	return withdrawn, attrs, reachable, nil
}

func decodePathAttributes(data []byte) ([]PathAttribute, error) {
	var attrs []PathAttribute
	for offset := 0; offset < len(data); {
		if len(data)-offset < 3 {
			return nil, fmt.Errorf("%w: truncated attribute header", ErrMalformedAttribute)
		}
		flags := AttributeFlags(data[offset])
		if flags&^(AttrOptional|AttrTransitive|AttrPartial|AttrExtendedLength) != 0 {
			return nil, fmt.Errorf("%w: reserved flag bits set in 0x%02x", ErrMalformedAttribute, byte(flags))
		}
		typeCode := data[offset+1]
		if typeCode == 0 {
			return nil, fmt.Errorf("%w: path attribute type zero", ErrMalformedAttribute)
		}

		headerLen := 3
		valueLen := int(data[offset+2])
		if flags.ExtendedLength() {
			if len(data)-offset < 4 {
				return nil, fmt.Errorf("%w: truncated extended-length header", ErrMalformedAttribute)
			}
			valueLen = int(binary.BigEndian.Uint16(data[offset+2 : offset+4]))
			headerLen = 4
		}
		if valueLen > len(data)-offset-headerLen {
			return nil, fmt.Errorf(
				"%w: type %d length %d exceeds remaining %d bytes",
				ErrMalformedAttribute, typeCode, valueLen, len(data)-offset-headerLen,
			)
		}

		valueStart := offset + headerLen
		value := append([]byte(nil), data[valueStart:valueStart+valueLen]...)
		attrs = append(attrs, PathAttribute{Flags: flags, TypeCode: typeCode, Value: value})
		offset = valueStart + valueLen
	}
	return attrs, nil
}

func decodeNLRIList(data []byte, addPath bool, kind string) ([]NLRI, error) {
	var entries []NLRI
	for offset := 0; offset < len(data); {
		entry, next, err := decodeOneNLRI(data, offset, addPath)
		if err != nil {
			return nil, fmt.Errorf("%w: %s at byte %d: %v", ErrMalformedUpdate, kind, offset, err)
		}
		entries = append(entries, entry)
		offset = next
	}
	return entries, nil
}

func decodeOneNLRI(data []byte, offset int, addPath bool) (NLRI, int, error) {
	var pathID uint32
	if addPath {
		if len(data)-offset < 4 {
			return NLRI{}, 0, fmt.Errorf("%w: truncated path ID", ErrInvalidNLRI)
		}
		pathID = binary.BigEndian.Uint32(data[offset : offset+4])
		offset += 4
	}
	if offset >= len(data) {
		return NLRI{}, 0, fmt.Errorf("%w: missing prefix length", ErrInvalidNLRI)
	}
	bits := int(data[offset])
	offset++
	if bits > 32 {
		return NLRI{}, 0, fmt.Errorf("%w: prefix length %d exceeds IPv4 maximum", ErrInvalidNLRI, bits)
	}
	octets := (bits + 7) / 8
	if octets > len(data)-offset {
		return NLRI{}, 0, fmt.Errorf("%w: prefix needs %d octets, only %d remain", ErrInvalidNLRI, octets, len(data)-offset)
	}
	var raw [4]byte
	copy(raw[:], data[offset:offset+octets])
	if bits%8 != 0 {
		unusedMask := byte(0xff << (8 - bits%8))
		if raw[octets-1]&^unusedMask != 0 {
			return NLRI{}, 0, fmt.Errorf("%w: non-zero unused prefix bits", ErrInvalidNLRI)
		}
		raw[octets-1] &= unusedMask
	}
	addr := netip.AddrFrom4(raw)
	return NLRI{
		Prefix: netip.PrefixFrom(addr, bits),
		PathID: pathID,
	}, offset + octets, nil
}
