// Package rtr implements the RPKI-to-Router (RTR) protocol version 1
// (RFC 8210) PDUs, a transactional cache synchronizer, and immutable cache
// snapshots.
//
// ASPA PDUs (type 11) are supported as the RTR extension used by the ASPA
// drafts.  They are encoded with the version-1 header used by the rest of this
// package and the version-2 ASPA payload layout (flags, zero, customer ASN,
// provider ASNs).  Decoding accepts version 1 or 2 for ASPA PDUs.
package rtr

import (
	"encoding/binary"
	"errors"
	"fmt"
	"io"
	"net/netip"
)

const (
	// ProtocolVersion1 is the RFC 8210 protocol version.
	ProtocolVersion1 = 1
	// ProtocolVersion2 is accepted for ASPA PDUs from RTR version 2 caches.
	ProtocolVersion2 = 2

	// HeaderLen is the length of every RTR PDU header.
	HeaderLen = 8
	// MaxPDULength caps allocations made by ReadPDU for untrusted input.
	MaxPDULength = 16 << 20
)

// PDUType is the RTR PDU type octet.
type PDUType uint8

const (
	TypeSerialNotify  PDUType = 0
	TypeSerialQuery   PDUType = 1
	TypeResetQuery    PDUType = 2
	TypeCacheResponse PDUType = 3
	TypeIPv4Prefix    PDUType = 4
	// Type 5 is reserved in RFC 8210.
	TypeIPv6Prefix  PDUType = 6
	TypeEndOfData   PDUType = 7
	TypeCacheReset  PDUType = 8
	TypeRouterKey   PDUType = 9
	TypeErrorReport PDUType = 10
	TypeASPA        PDUType = 11
)

// Short aliases for the PDU types.
const (
	SerialNotify  = TypeSerialNotify
	SerialQuery   = TypeSerialQuery
	ResetQuery    = TypeResetQuery
	CacheResponse = TypeCacheResponse
	IPv4Prefix    = TypeIPv4Prefix
	IPv6Prefix    = TypeIPv6Prefix
	EndOfData     = TypeEndOfData
	CacheReset    = TypeCacheReset
	RouterKey     = TypeRouterKey
	ErrorReport   = TypeErrorReport
	TypeIPv4      = TypeIPv4Prefix
	TypeIPv6      = TypeIPv6Prefix
)

func (t PDUType) String() string {
	switch t {
	case TypeSerialNotify:
		return "SerialNotify"
	case TypeSerialQuery:
		return "SerialQuery"
	case TypeResetQuery:
		return "ResetQuery"
	case TypeCacheResponse:
		return "CacheResponse"
	case TypeIPv4Prefix:
		return "IPv4Prefix"
	case TypeIPv6Prefix:
		return "IPv6Prefix"
	case TypeEndOfData:
		return "EndOfData"
	case TypeCacheReset:
		return "CacheReset"
	case TypeRouterKey:
		return "RouterKey"
	case TypeErrorReport:
		return "ErrorReport"
	case TypeASPA:
		return "ASPA"
	default:
		return fmt.Sprintf("PDUType(%d)", uint8(t))
	}
}

// PrefixPDU is the content of an IPv4 or IPv6 Prefix PDU.
type PrefixPDU struct {
	Announce  bool
	Prefix    netip.Prefix
	MaxLength uint8
	ASN       uint32
}

// ASPAPDU is the content of an ASPA PDU.
type ASPAPDU struct {
	Announce  bool
	Customer  uint32
	Providers []uint32
}

// ASPA is an alias for ASPAPDU.
type ASPA = ASPAPDU

// PDU is a decoded RTR PDU.  Only the fields relevant to Type are populated.
type PDU struct {
	Version   uint8
	Type      PDUType
	SessionID uint16
	Serial    uint32
	ErrorCode ErrorCode

	Encapsulated []byte
	ErrorText    string

	Prefix *PrefixPDU
	ASPA   *ASPAPDU
}

// NewSerialNotify constructs a Serial Notify PDU.
func NewSerialNotify(sessionID uint16, serial uint32) PDU {
	return PDU{Version: ProtocolVersion1, Type: TypeSerialNotify, SessionID: sessionID, Serial: serial}
}

// NewSerialQuery constructs a Serial Query PDU.
func NewSerialQuery(sessionID uint16, serial uint32) PDU {
	return PDU{Version: ProtocolVersion1, Type: TypeSerialQuery, SessionID: sessionID, Serial: serial}
}

// NewResetQuery constructs a Reset Query PDU.
func NewResetQuery() PDU {
	return PDU{Version: ProtocolVersion1, Type: TypeResetQuery}
}

// NewCacheResponse constructs a Cache Response PDU.
func NewCacheResponse(sessionID uint16) PDU {
	return PDU{Version: ProtocolVersion1, Type: TypeCacheResponse, SessionID: sessionID}
}

// NewEndOfData constructs an End of Data PDU.
func NewEndOfData(sessionID uint16, serial uint32) PDU {
	return PDU{Version: ProtocolVersion1, Type: TypeEndOfData, SessionID: sessionID, Serial: serial}
}

// NewCacheReset constructs a Cache Reset PDU.
func NewCacheReset() PDU {
	return PDU{Version: ProtocolVersion1, Type: TypeCacheReset}
}

// NewErrorReport constructs an Error Report PDU carrying a copy of the
// erroneous PDU and a UTF-8 error text.
func NewErrorReport(code ErrorCode, encapsulated []byte, text string) PDU {
	return PDU{
		Version:      ProtocolVersion1,
		Type:         TypeErrorReport,
		ErrorCode:    code,
		Encapsulated: append([]byte(nil), encapsulated...),
		ErrorText:    text,
	}
}

// NewIPv4Prefix constructs an IPv4 Prefix announcement or withdrawal.
// A zero maxLength means the prefix length.
func NewIPv4Prefix(announce bool, prefix netip.Prefix, maxLength uint8, asn uint32) (PDU, error) {
	if !prefix.IsValid() || !prefix.Addr().Is4() {
		return PDU{}, corruptf("IPv4 Prefix PDU requires an IPv4 prefix")
	}
	record, err := newPrefixRecord(announce, prefix, maxLength, asn, 32)
	if err != nil {
		return PDU{}, err
	}
	return PDU{Version: ProtocolVersion1, Type: TypeIPv4Prefix, Prefix: record}, nil
}

// NewIPv6Prefix constructs an IPv6 Prefix announcement or withdrawal.
// A zero maxLength means the prefix length.
func NewIPv6Prefix(announce bool, prefix netip.Prefix, maxLength uint8, asn uint32) (PDU, error) {
	if !prefix.IsValid() || !prefix.Addr().Is6() {
		return PDU{}, corruptf("IPv6 Prefix PDU requires an IPv6 prefix")
	}
	record, err := newPrefixRecord(announce, prefix, maxLength, asn, 128)
	if err != nil {
		return PDU{}, err
	}
	return PDU{Version: ProtocolVersion1, Type: TypeIPv6Prefix, Prefix: record}, nil
}

// MustIPv4Prefix is NewIPv4Prefix with programmer-error panics.
func MustIPv4Prefix(announce bool, prefix netip.Prefix, maxLength uint8, asn uint32) PDU {
	pdu, err := NewIPv4Prefix(announce, prefix, maxLength, asn)
	if err != nil {
		panic(err)
	}
	return pdu
}

// MustIPv6Prefix is NewIPv6Prefix with programmer-error panics.
func MustIPv6Prefix(announce bool, prefix netip.Prefix, maxLength uint8, asn uint32) PDU {
	pdu, err := NewIPv6Prefix(announce, prefix, maxLength, asn)
	if err != nil {
		panic(err)
	}
	return pdu
}

// NewIPv4Announcement is a convenience wrapper for an announcement.
func NewIPv4Announcement(prefix netip.Prefix, maxLength uint8, asn uint32) (PDU, error) {
	return NewIPv4Prefix(true, prefix, maxLength, asn)
}

// NewIPv4Withdrawal is a convenience wrapper for a withdrawal.
func NewIPv4Withdrawal(prefix netip.Prefix, maxLength uint8, asn uint32) (PDU, error) {
	return NewIPv4Prefix(false, prefix, maxLength, asn)
}

// NewIPv6Announcement is a convenience wrapper for an announcement.
func NewIPv6Announcement(prefix netip.Prefix, maxLength uint8, asn uint32) (PDU, error) {
	return NewIPv6Prefix(true, prefix, maxLength, asn)
}

// NewIPv6Withdrawal is a convenience wrapper for a withdrawal.
func NewIPv6Withdrawal(prefix netip.Prefix, maxLength uint8, asn uint32) (PDU, error) {
	return NewIPv6Prefix(false, prefix, maxLength, asn)
}

// NewASPA constructs an ASPA PDU.  Withdrawals carry the customer ASN and
// ignore the provider list.
func NewASPA(announce bool, customer uint32, providers ...uint32) (PDU, error) {
	if customer == 0 {
		return PDU{}, corruptf("ASPA PDU has zero customer ASN")
	}
	record := &ASPAPDU{
		Announce:  announce,
		Customer:  customer,
		Providers: append([]uint32(nil), providers...),
	}
	if !announce {
		record.Providers = nil
	}
	return PDU{Version: ProtocolVersion1, Type: TypeASPA, ASPA: record}, nil
}

// MustASPA is NewASPA with programmer-error panics.
func MustASPA(announce bool, customer uint32, providers ...uint32) PDU {
	pdu, err := NewASPA(announce, customer, providers...)
	if err != nil {
		panic(err)
	}
	return pdu
}

func newPrefixRecord(announce bool, prefix netip.Prefix, maxLength uint8, asn uint32, width int) (*PrefixPDU, error) {
	if prefix.Addr().Zone() != "" {
		return nil, corruptf("prefix has a zone")
	}
	bits := prefix.Bits()
	if bits < 0 || bits > width {
		return nil, corruptf("prefix length %d exceeds address width %d", bits, width)
	}
	prefix = prefix.Masked()
	max := int(maxLength)
	if max == 0 && bits > 0 {
		max = bits
	}
	if max < bits || max > width {
		return nil, corruptf("maxLength %d is invalid for prefix length %d (address width %d)", max, bits, width)
	}
	return &PrefixPDU{
		Announce:  announce,
		Prefix:    prefix,
		MaxLength: uint8(max),
		ASN:       asn,
	}, nil
}

// Encode serializes the PDU to its RFC 8210 wire representation.
func (p PDU) Encode() ([]byte, error) {
	return EncodePDU(&p)
}

// MarshalBinary implements encoding.BinaryMarshaler.
func (p PDU) MarshalBinary() ([]byte, error) {
	return EncodePDU(&p)
}

// UnmarshalBinary implements encoding.BinaryUnmarshaler.
func (p *PDU) UnmarshalBinary(data []byte) error {
	decoded, err := DecodePDU(data)
	if err != nil {
		return err
	}
	*p = *decoded
	return nil
}

// EncodePDU serializes p.
func EncodePDU(p *PDU) ([]byte, error) {
	if p == nil {
		return nil, corruptf("nil PDU")
	}
	version := p.Version
	if version == 0 {
		version = ProtocolVersion1
	}
	switch p.Type {
	case TypeSerialNotify, TypeSerialQuery:
		if err := checkVersion(p.Type, version); err != nil {
			return nil, err
		}
		buf := make([]byte, 12)
		putHeader(buf, version, p.Type, p.SessionID, 12)
		binary.BigEndian.PutUint32(buf[8:], p.Serial)
		return buf, nil
	case TypeResetQuery:
		if err := checkVersion(p.Type, version); err != nil {
			return nil, err
		}
		buf := make([]byte, 8)
		putHeader(buf, version, p.Type, 0, 8)
		return buf, nil
	case TypeCacheResponse:
		if err := checkVersion(p.Type, version); err != nil {
			return nil, err
		}
		buf := make([]byte, 8)
		putHeader(buf, version, p.Type, p.SessionID, 8)
		return buf, nil
	case TypeEndOfData:
		if err := checkVersion(p.Type, version); err != nil {
			return nil, err
		}
		buf := make([]byte, 12)
		putHeader(buf, version, p.Type, p.SessionID, 12)
		binary.BigEndian.PutUint32(buf[8:], p.Serial)
		return buf, nil
	case TypeCacheReset:
		if err := checkVersion(p.Type, version); err != nil {
			return nil, err
		}
		buf := make([]byte, 8)
		putHeader(buf, version, p.Type, 0, 8)
		return buf, nil
	case TypeIPv4Prefix:
		if err := checkVersion(p.Type, version); err != nil {
			return nil, err
		}
		return encodePrefixPDU(version, TypeIPv4Prefix, p.Prefix, 4, 32)
	case TypeIPv6Prefix:
		if err := checkVersion(p.Type, version); err != nil {
			return nil, err
		}
		return encodePrefixPDU(version, TypeIPv6Prefix, p.Prefix, 16, 128)
	case TypeErrorReport:
		if err := checkVersion(p.Type, version); err != nil {
			return nil, err
		}
		enc := p.Encapsulated
		text := []byte(p.ErrorText)
		length := 12 + len(enc) + len(text)
		if uint64(length) > uint64(^uint32(0)) {
			return nil, corruptf("Error Report PDU too large")
		}
		buf := make([]byte, length)
		putHeader(buf, version, p.Type, uint16(p.ErrorCode), uint32(length))
		binary.BigEndian.PutUint32(buf[8:], uint32(len(enc)))
		copy(buf[12:], enc)
		copy(buf[12+len(enc):], text)
		return buf, nil
	case TypeASPA:
		if version != ProtocolVersion1 && version != ProtocolVersion2 {
			return nil, &ProtocolError{Code: CodeUnsupportedProtocolVersion, Message: fmt.Sprintf("ASPA PDU version %d", version)}
		}
		if p.ASPA == nil {
			return nil, corruptf("missing ASPA payload")
		}
		return encodeASPA(version, p.ASPA)
	default:
		return nil, &ProtocolError{Code: CodeUnsupportedPDUType, Message: p.Type.String()}
	}
}

func checkVersion(t PDUType, version uint8) error {
	if version != ProtocolVersion1 {
		return &ProtocolError{
			Code:    CodeUnsupportedProtocolVersion,
			Message: fmt.Sprintf("%s PDU version %d", t, version),
		}
	}
	return nil
}

func putHeader(buf []byte, version uint8, typ PDUType, field uint16, length uint32) {
	buf[0] = version
	buf[1] = byte(typ)
	binary.BigEndian.PutUint16(buf[2:4], field)
	binary.BigEndian.PutUint32(buf[4:8], length)
}

func encodePrefixPDU(version uint8, typ PDUType, rec *PrefixPDU, addrLen int, width int) ([]byte, error) {
	if rec == nil {
		return nil, corruptf("missing prefix payload")
	}
	if !rec.Prefix.IsValid() {
		return nil, corruptf("invalid prefix")
	}
	if rec.Prefix.Addr().Zone() != "" {
		return nil, corruptf("prefix has a zone")
	}
	prefix := rec.Prefix
	if prefix.Addr().BitLen() != width || addrLen != width/8 {
		return nil, corruptf("prefix family does not match %s PDU", typ)
	}
	bits := prefix.Bits()
	if bits < 0 || bits > width {
		return nil, corruptf("invalid prefix length %d", bits)
	}
	prefix = prefix.Masked()
	max := int(rec.MaxLength)
	if max == 0 && bits > 0 {
		max = bits
	}
	if bits < 0 || bits > width || max < bits || max > width {
		return nil, corruptf("invalid prefix length %d / maxLength %d", bits, max)
	}

	length := HeaderLen + 4 + addrLen + 4
	buf := make([]byte, length)
	putHeader(buf, version, typ, 0, uint32(length))
	flags := byte(0)
	if rec.Announce {
		flags = 1
	}
	buf[8] = flags
	buf[9] = byte(bits)
	buf[10] = byte(max)
	buf[11] = 0
	if addrLen == 4 {
		a := prefix.Addr().As4()
		copy(buf[12:16], a[:])
	} else {
		a := prefix.Addr().As16()
		copy(buf[12:28], a[:])
	}
	binary.BigEndian.PutUint32(buf[12+addrLen:], rec.ASN)
	return buf, nil
}

func encodeASPA(version uint8, rec *ASPAPDU) ([]byte, error) {
	if rec.Customer == 0 {
		return nil, corruptf("ASPA PDU has zero customer ASN")
	}
	providers := rec.Providers
	if !rec.Announce {
		providers = nil
	}
	if uint64(len(providers)) > (uint64(^uint32(0))-12)/4 {
		return nil, corruptf("ASPA provider list is too large")
	}
	length := 12 + 4*len(providers)
	buf := make([]byte, length)
	flags := byte(0)
	if rec.Announce {
		flags = 1
	}
	putHeader(buf, version, TypeASPA, uint16(flags)<<8, uint32(length))
	binary.BigEndian.PutUint32(buf[8:], rec.Customer)
	off := 12
	for _, provider := range providers {
		binary.BigEndian.PutUint32(buf[off:], provider)
		off += 4
	}
	return buf, nil
}

// DecodePDU decodes exactly one PDU.  Trailing bytes are an error; use
// DecodeFirst or ReadPDU for a stream.
func DecodePDU(data []byte) (*PDU, error) {
	if len(data) < HeaderLen {
		return nil, corruptf("short PDU header: %d bytes", len(data))
	}
	length := binary.BigEndian.Uint32(data[4:8])
	if length < HeaderLen {
		return nil, corruptf("PDU length %d is shorter than header", length)
	}
	if int(length) != len(data) {
		return nil, corruptf("PDU length %d does not match buffer length %d", length, len(data))
	}
	return decodeOne(data)
}

// Decode is an alias for DecodePDU.
func Decode(data []byte) (*PDU, error) { return DecodePDU(data) }

// DecodeFirst decodes the first PDU in data and returns the remaining bytes.
func DecodeFirst(data []byte) (*PDU, []byte, error) {
	if len(data) < HeaderLen {
		return nil, nil, corruptf("short PDU header: %d bytes", len(data))
	}
	length := binary.BigEndian.Uint32(data[4:8])
	if length < HeaderLen {
		return nil, nil, corruptf("PDU length %d is shorter than header", length)
	}
	if uint64(length) > uint64(len(data)) {
		return nil, nil, io.ErrUnexpectedEOF
	}
	p, err := decodeOne(data[:length])
	if err != nil {
		return nil, nil, err
	}
	return p, data[length:], nil
}

// DecodeAll decodes a buffer containing consecutive PDUs.
func DecodeAll(data []byte) ([]PDU, error) {
	var out []PDU
	for len(data) > 0 {
		p, rest, err := DecodeFirst(data)
		if err != nil {
			return out, err
		}
		out = append(out, *p)
		data = rest
	}
	return out, nil
}

// ReadPDU reads and decodes one PDU from r.
func ReadPDU(r io.Reader) (*PDU, error) {
	header := make([]byte, HeaderLen)
	if _, err := io.ReadFull(r, header); err != nil {
		return nil, err
	}
	length := binary.BigEndian.Uint32(header[4:8])
	if length < HeaderLen {
		return nil, corruptf("PDU length %d is shorter than header", length)
	}
	if length > MaxPDULength {
		return nil, corruptf("PDU length %d exceeds maximum %d", length, MaxPDULength)
	}
	if uint64(length) > uint64(maxInt()) {
		return nil, corruptf("PDU length %d is too large", length)
	}
	buf := make([]byte, int(length))
	copy(buf, header)
	if _, err := io.ReadFull(r, buf[HeaderLen:]); err != nil {
		if errors.Is(err, io.EOF) || errors.Is(err, io.ErrUnexpectedEOF) {
			return nil, io.ErrUnexpectedEOF
		}
		return nil, err
	}
	return decodeOne(buf)
}

func maxInt() int {
	return int(^uint(0) >> 1)
}

func decodeOne(data []byte) (*PDU, error) {
	version := data[0]
	typ := PDUType(data[1])
	field := binary.BigEndian.Uint16(data[2:4])
	length := binary.BigEndian.Uint32(data[4:8])

	if version != ProtocolVersion1 && !(typ == TypeASPA && version == ProtocolVersion2) {
		return nil, &ProtocolError{
			Code:    CodeUnsupportedProtocolVersion,
			Message: fmt.Sprintf("version %d for %s", version, typ),
		}
	}

	p := &PDU{Version: version, Type: typ}
	switch typ {
	case TypeSerialNotify, TypeSerialQuery, TypeCacheResponse, TypeEndOfData:
		if length != 12 && typ != TypeCacheResponse {
			return nil, corruptf("%s PDU length %d, want 12", typ, length)
		}
		if typ == TypeCacheResponse {
			if length != 8 {
				return nil, corruptf("CacheResponse PDU length %d, want 8", length)
			}
			p.SessionID = field
			return p, nil
		}
		p.SessionID = field
		p.Serial = binary.BigEndian.Uint32(data[8:12])
		return p, nil
	case TypeResetQuery, TypeCacheReset:
		if length != 8 {
			return nil, corruptf("%s PDU length %d, want 8", typ, length)
		}
		return p, nil
	case TypeIPv4Prefix:
		if length != 20 {
			return nil, corruptf("IPv4 Prefix PDU length %d, want 20", length)
		}
		rec, err := decodePrefixPDU(data[8:], 4, 32)
		if err != nil {
			return nil, err
		}
		p.Prefix = rec
		return p, nil
	case TypeIPv6Prefix:
		if length != 32 {
			return nil, corruptf("IPv6 Prefix PDU length %d, want 32", length)
		}
		rec, err := decodePrefixPDU(data[8:], 16, 128)
		if err != nil {
			return nil, err
		}
		p.Prefix = rec
		return p, nil
	case TypeErrorReport:
		if length < 12 {
			return nil, corruptf("Error Report PDU length %d, want at least 12", length)
		}
		p.ErrorCode = ErrorCode(field)
		encLen := binary.BigEndian.Uint32(data[8:12])
		if uint64(12)+uint64(encLen) > uint64(length) {
			return nil, corruptf("Error Report encapsulated PDU length %d exceeds PDU length %d", encLen, length)
		}
		end := 12 + int(encLen)
		p.Encapsulated = append([]byte(nil), data[12:end]...)
		p.ErrorText = string(data[end:])
		return p, nil
	case TypeASPA:
		if length < 12 || (length-12)%4 != 0 {
			return nil, corruptf("ASPA PDU length %d is invalid", length)
		}
		rec, err := decodeASPA(byte(field>>8), data[8:])
		if err != nil {
			return nil, err
		}
		p.ASPA = rec
		return p, nil
	case TypeRouterKey:
		return nil, &ProtocolError{Code: CodeUnsupportedPDUType, Message: "Router Key PDU is not supported"}
	default:
		return nil, &ProtocolError{Code: CodeUnsupportedPDUType, Message: typ.String()}
	}
}

func decodePrefixPDU(payload []byte, addrLen, width int) (*PrefixPDU, error) {
	if len(payload) != 4+addrLen+4 {
		return nil, corruptf("prefix payload length %d is invalid", len(payload))
	}
	flags := payload[0]
	bits := int(payload[1])
	max := int(payload[2])
	if bits > width || max < bits || max > width {
		return nil, corruptf("invalid prefix length %d / maxLength %d", bits, max)
	}
	var addr netip.Addr
	if addrLen == 4 {
		var a [4]byte
		copy(a[:], payload[4:8])
		addr = netip.AddrFrom4(a)
	} else {
		var a [16]byte
		copy(a[:], payload[4:20])
		addr = netip.AddrFrom16(a)
	}
	prefix := netip.PrefixFrom(addr, bits).Masked()
	asn := binary.BigEndian.Uint32(payload[4+addrLen : 8+addrLen])
	return &PrefixPDU{
		Announce:  flags&1 == 1,
		Prefix:    prefix,
		MaxLength: uint8(max),
		ASN:       asn,
	}, nil
}

func decodeASPA(flags byte, payload []byte) (*ASPAPDU, error) {
	if len(payload) < 4 || (len(payload)-4)%4 != 0 {
		return nil, corruptf("ASPA payload length %d is invalid", len(payload))
	}
	// Older 8210bis drafts placed flags, a zero byte, and a 16-bit provider
	// count at the start of the payload.  Accept that layout as well when the
	// header's two-byte field is zero.  Latest ASPA PDUs put flags in the
	// header and start the payload with the customer ASN.
	if flags == 0 && len(payload) >= 8 && payload[0] <= 1 && payload[1] == 0 {
		count := int(binary.BigEndian.Uint16(payload[2:4]))
		if 8+4*count == len(payload) {
			customer := binary.BigEndian.Uint32(payload[4:8])
			if customer == 0 {
				return nil, corruptf("ASPA PDU has zero customer ASN")
			}
			rec := &ASPAPDU{Announce: payload[0]&1 == 1, Customer: customer}
			for off := 8; off < len(payload); off += 4 {
				rec.Providers = append(rec.Providers, binary.BigEndian.Uint32(payload[off:off+4]))
			}
			if !rec.Announce {
				rec.Providers = nil
			}
			return rec, nil
		}
	}
	customer := binary.BigEndian.Uint32(payload[0:4])
	if customer == 0 {
		return nil, corruptf("ASPA PDU has zero customer ASN")
	}
	rec := &ASPAPDU{Announce: flags&1 == 1, Customer: customer}
	for off := 4; off < len(payload); off += 4 {
		rec.Providers = append(rec.Providers, binary.BigEndian.Uint32(payload[off:off+4]))
	}
	if !rec.Announce {
		rec.Providers = nil
	}
	return rec, nil
}
