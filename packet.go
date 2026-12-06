package hip

import (
	"bytes"
	"encoding/binary"
	"encoding/hex"
	"fmt"
	"strings"
)

const (
	// HIPHeaderLen is the fixed-size HIPv2 packet header.
	HIPHeaderLen = 40
	// IPv6NoNextHeader is the Next Header value used by HIP control packets.
	IPv6NoNextHeader = 59
	// IPProtocolHIP is the IANA protocol number for HIP.
	IPProtocolHIP = 139
	// Version2 is the HIP protocol version implemented by this package.
	Version2 = 2
)

// PacketType identifies a HIP control packet.
type PacketType uint8

const (
	PacketI1     PacketType = 1
	PacketR1     PacketType = 2
	PacketI2     PacketType = 3
	PacketR2     PacketType = 4
	PacketUpdate PacketType = 16
	PacketNotify PacketType = 17
	PacketClose  PacketType = 18
	PacketCloseA PacketType = 19
)

// Short packet type aliases.
const (
	I1     = PacketI1
	R1     = PacketR1
	I2     = PacketI2
	R2     = PacketR2
	UPDATE = PacketUpdate
)

func (t PacketType) String() string {
	switch t {
	case PacketI1:
		return "I1"
	case PacketR1:
		return "R1"
	case PacketI2:
		return "I2"
	case PacketR2:
		return "R2"
	case PacketUpdate:
		return "UPDATE"
	case PacketNotify:
		return "NOTIFY"
	case PacketClose:
		return "CLOSE"
	case PacketCloseA:
		return "CLOSE_ACK"
	default:
		return fmt.Sprintf("PacketType(%d)", uint8(t))
	}
}

// ParameterType is the 16-bit HIP TLV type.
type ParameterType uint16

// RFC 7401 parameter type assignments.
const (
	ParamESPInfo           ParameterType = 65
	ParamR1Counter         ParameterType = 129
	ParamPuzzle            ParameterType = 257
	ParamSolution          ParameterType = 321
	ParamSeq               ParameterType = 385
	ParamACK               ParameterType = 449
	ParamDHGroupList       ParameterType = 511
	ParamDiffieHellman     ParameterType = 513
	ParamEncrypted         ParameterType = 641
	ParamHostID            ParameterType = 705
	ParamHITSuiteList      ParameterType = 715
	ParamCert              ParameterType = 768
	ParamNotification      ParameterType = 832
	ParamEchoRequestSigned ParameterType = 897
	ParamESPTransform      ParameterType = 4095
	ParamHIPMAC            ParameterType = 61505
	ParamHIPMAC2           ParameterType = 61569
	ParamHIPSignature2     ParameterType = 61633
	ParamHIPSignature      ParameterType = 61697
)

// Common aliases, kept for callers that use the RFC names verbatim.
const (
	HOST_ID         = ParamHostID
	HIT_SUITE_LIST  = ParamHITSuiteList
	R1_COUNTER      = ParamR1Counter
	PUZZLE          = ParamPuzzle
	SOLUTION        = ParamSolution
	DIFFIE_HELLMAN  = ParamDiffieHellman
	HIP_MAC         = ParamHIPMAC
	HIP_MAC_2       = ParamHIPMAC2
	HIP_SIGNATURE   = ParamHIPSignature
	HIP_SIGNATURE_2 = ParamHIPSignature2
)

// ParamUpdateID is the RFC 7401 SEQ parameter used as the monotonic
// UPDATE identifier.
const ParamUpdateID = ParamSeq

// Control bits are numbered from the MSB (bit 0) to the LSB (bit 15),
// as required by RFC 7401.
const (
	ControlOriginator uint16 = 1 << 15
	ControlAnonymous  uint16 = 1 << 14
)

// HIT is the 128-bit Host Identity Tag carried in the fixed header.
type HIT [16]byte

func (h HIT) String() string { return hex.EncodeToString(h[:]) }

func (h HIT) IsZero() bool { return h == HIT{} }

// ParseHIT parses the hexadecimal representation of a HIT.
func ParseHIT(s string) (HIT, error) {
	var h HIT
	b, err := hex.DecodeString(strings.ReplaceAll(s, ":", ""))
	if err != nil {
		return h, err
	}
	if len(b) != len(h) {
		return h, fmt.Errorf("%w: HIT must be 16 bytes", ErrBadHIT)
	}
	copy(h[:], b)
	return h, nil
}

// HITFromString is an alias for ParseHIT.
func HITFromString(s string) (HIT, error) { return ParseHIT(s) }

// Parameter is one HIP TLV. Value excludes the four-byte Type/Length
// prefix and excludes the zero padding required for 8-byte alignment.
type Parameter struct {
	Type  ParameterType
	Value []byte
}

// NewParameter returns a TLV with a copy of value.
func NewParameter(t ParameterType, value []byte) Parameter {
	return Parameter{Type: t, Value: append([]byte(nil), value...)}
}

func paddedLen(n int) int { return (n + 7) &^ 7 }

func align8(n int) int { return paddedLen(n) }

// Marshal encodes a parameter, including its required zero padding.
func (p Parameter) Marshal() ([]byte, error) {
	if len(p.Value) > 0xffff {
		return nil, fmt.Errorf("%w: parameter %d is too large", ErrBadParameter, p.Type)
	}
	total := align8(4 + len(p.Value))
	out := make([]byte, total)
	binary.BigEndian.PutUint16(out[0:2], uint16(p.Type))
	binary.BigEndian.PutUint16(out[2:4], uint16(len(p.Value)))
	copy(out[4:], p.Value)
	return out, nil
}

// Packet is a decoded HIPv2 control packet. HeaderLength and Checksum are
// derived on output; the values populated by ParsePacket are informational.
type Packet struct {
	NextHeader   uint8
	HeaderLength uint8
	PacketType   PacketType
	Version      uint8
	Checksum     uint16
	Controls     uint16
	SenderHIT    HIT
	ReceiverHIT  HIT
	Parameters   []Parameter
}

// NewPacket creates a packet with the fixed HIPv2 version/S-bit values.
func NewPacket(t PacketType, sender, receiver HIT) *Packet {
	return &Packet{
		NextHeader:  IPv6NoNextHeader,
		PacketType:  t,
		Version:     Version2,
		SenderHIT:   sender,
		ReceiverHIT: receiver,
	}
}

// Param returns the first parameter of type t.
func (p *Packet) Param(t ParameterType) (Parameter, bool) {
	for _, p := range p.Parameters {
		if p.Type == t {
			return p, true
		}
	}
	return Parameter{}, false
}

// ParamValue returns a copy of the value of the first parameter of type t.
func (p *Packet) ParamValue(t ParameterType) ([]byte, bool) {
	if param, ok := p.Param(t); ok {
		return append([]byte(nil), param.Value...), true
	}
	return nil, false
}

// ParamIndex returns the index of the first parameter of type t, or -1.
func (p *Packet) ParamIndex(t ParameterType) int {
	for i := range p.Parameters {
		if p.Parameters[i].Type == t {
			return i
		}
	}
	return -1
}

// SetParameter replaces a parameter or inserts it at its sorted position.
func (p *Packet) SetParameter(t ParameterType, value []byte) {
	for i := range p.Parameters {
		if p.Parameters[i].Type == t {
			p.Parameters[i].Value = append([]byte(nil), value...)
			return
		}
	}
	param := NewParameter(t, value)
	pos := len(p.Parameters)
	for i := range p.Parameters {
		if p.Parameters[i].Type > t {
			pos = i
			break
		}
	}
	p.Parameters = append(p.Parameters, Parameter{})
	copy(p.Parameters[pos+1:], p.Parameters[pos:])
	p.Parameters[pos] = param
}

// DeleteParameter removes all parameters of type t.
func (p *Packet) DeleteParameter(t ParameterType) {
	out := p.Parameters[:0]
	for _, param := range p.Parameters {
		if param.Type != t {
			out = append(out, param)
		}
	}
	p.Parameters = out
}

func validateParameterOrder(params []Parameter) error {
	for i := 1; i < len(params); i++ {
		if params[i].Type <= params[i-1].Type {
			return fmt.Errorf("%w: %d follows %d", ErrParameterOrder, params[i].Type, params[i-1].Type)
		}
	}
	return nil
}

func (p *Packet) marshalPrefix(limit int, checksumZero bool) ([]byte, error) {
	if limit < 0 || limit > len(p.Parameters) {
		return nil, fmt.Errorf("%w: invalid parameter prefix", ErrBadPacket)
	}
	if err := validateParameterOrder(p.Parameters[:limit]); err != nil {
		return nil, err
	}
	var body bytes.Buffer
	for _, param := range p.Parameters[:limit] {
		b, err := param.Marshal()
		if err != nil {
			return nil, err
		}
		body.Write(b)
	}
	total := HIPHeaderLen + body.Len()
	if total%8 != 0 || total/8-1 > 255 {
		return nil, fmt.Errorf("%w: packet size %d", ErrBadPacket, total)
	}
	out := make([]byte, total)
	out[0] = p.NextHeader
	out[1] = uint8(total/8 - 1)
	if p.Version != 0 && p.Version != Version2 {
		return nil, fmt.Errorf("%w: cannot encode version %d", ErrBadVersion, p.Version)
	}
	if p.PacketType == 0 {
		return nil, fmt.Errorf("%w: reserved packet type zero", ErrBadHeader)
	}
	if uint8(p.PacketType) > 0x7f {
		return nil, fmt.Errorf("%w: packet type does not fit in seven bits", ErrBadHeader)
	}
	out[2] = uint8(p.PacketType)
	out[3] = (Version2 << 4) | 0x01 // fixed P=0, VER=2, RES=0, S=1
	binary.BigEndian.PutUint16(out[4:6], 0)
	binary.BigEndian.PutUint16(out[6:8], p.Controls)
	copy(out[8:24], p.SenderHIT[:])
	copy(out[24:40], p.ReceiverHIT[:])
	copy(out[40:], body.Bytes())
	if !checksumZero {
		binary.BigEndian.PutUint16(out[4:6], Checksum(out))
	}
	return out, nil
}

// MarshalBinary encodes the packet and computes its checksum. Parameter
// types must already be strictly ascending; the function never reorders
// parameters and therefore cannot hide a reordering attack.
func (p *Packet) MarshalBinary() ([]byte, error) {
	out, err := p.marshalPrefix(len(p.Parameters), false)
	if err != nil {
		return nil, err
	}
	p.HeaderLength = out[1]
	p.Checksum = binary.BigEndian.Uint16(out[4:6])
	p.Version = Version2
	return out, nil
}

// MarshalWithPseudoHeader encodes the packet and computes its checksum
// over prefix | HIP packet, where prefix is an IPv4/IPv6 pseudo-header.
func (p *Packet) MarshalWithPseudoHeader(prefix []byte) ([]byte, error) {
	out, err := p.marshalPrefix(len(p.Parameters), true)
	if err != nil {
		return nil, err
	}
	binary.BigEndian.PutUint16(out[4:6], ChecksumWithPrefix(prefix, out))
	p.HeaderLength = out[1]
	p.Checksum = binary.BigEndian.Uint16(out[4:6])
	p.Version = Version2
	return out, nil
}

// Marshal computes the packet and its checksum.
func (p *Packet) Marshal() ([]byte, error) { return p.MarshalBinary() }

// SigningBytes returns the exact wire prefix covered by a signature or
// HMAC placed at parameter index limit. The checksum field is zero, and
// Header Length is adjusted to the length of that prefix, per RFC 7401.
func (p *Packet) SigningBytes(limit int) ([]byte, error) {
	return p.marshalPrefix(limit, true)
}

// Checksum returns the one's complement checksum of data.
func Checksum(data []byte) uint16 {
	return checksumFold(sum16(data))
}

func sum16(data []byte) uint32 {
	var sum uint32
	for len(data) >= 2 {
		sum += uint32(binary.BigEndian.Uint16(data[:2]))
		data = data[2:]
	}
	if len(data) == 1 {
		sum += uint32(data[0]) << 8
	}
	return sum
}

func checksumFold(sum uint32) uint16 {
	for sum>>16 != 0 {
		sum = (sum & 0xffff) + (sum >> 16)
	}
	return ^uint16(sum)
}

// ChecksumWithPrefix computes the checksum over prefix followed by data.
// It is used for the RFC 7401 IP pseudo-header. A valid packet with its
// checksum in place yields zero.
func ChecksumWithPrefix(prefix, data []byte) uint16 {
	return checksumFold(sum16(prefix) + sum16(data))
}

// IPv6PseudoHeader builds the IPv6 pseudo-header used by HIP checksums.
func IPv6PseudoHeader(source, destination [16]byte, hipPacketLen int) ([]byte, error) {
	if hipPacketLen < HIPHeaderLen || hipPacketLen > 0xffffffff {
		return nil, fmt.Errorf("%w: invalid HIP length %d", ErrBadPacket, hipPacketLen)
	}
	prefix := make([]byte, 40)
	copy(prefix[0:16], source[:])
	copy(prefix[16:32], destination[:])
	binary.BigEndian.PutUint32(prefix[32:36], uint32(hipPacketLen))
	// Three zero bytes followed by the upper-layer protocol number.
	prefix[39] = IPProtocolHIP
	return prefix, nil
}

// IPv4PseudoHeader builds the IPv4 pseudo-header used by HIP checksums.
func IPv4PseudoHeader(source, destination [4]byte, hipPacketLen int) ([]byte, error) {
	if hipPacketLen < HIPHeaderLen || hipPacketLen > 0xffff {
		return nil, fmt.Errorf("%w: invalid HIP length %d", ErrBadPacket, hipPacketLen)
	}
	prefix := make([]byte, 12)
	copy(prefix[0:4], source[:])
	copy(prefix[4:8], destination[:])
	prefix[9] = IPProtocolHIP
	binary.BigEndian.PutUint16(prefix[10:12], uint16(hipPacketLen))
	return prefix, nil
}

type parseOptions struct {
	skipChecksum bool
	pseudoHeader []byte
}

// ParsePacket decodes a complete HIP packet and verifies its checksum,
// fixed header flags, strict TLV ordering, and zero padding.
func ParsePacket(data []byte) (*Packet, error) {
	return parsePacket(data, parseOptions{})
}

// ParsePacketUnchecked is intended for callers that already verified the
// transport checksum. It still enforces all structural anti-smuggling rules.
func ParsePacketUnchecked(data []byte) (*Packet, error) {
	return parsePacket(data, parseOptions{skipChecksum: true})
}

// ParsePacketWithPseudoHeader validates the RFC 7401 checksum using the
// prefix returned by IPv4PseudoHeader or IPv6PseudoHeader.
func ParsePacketWithPseudoHeader(data, pseudoHeader []byte) (*Packet, error) {
	return parsePacket(data, parseOptions{pseudoHeader: pseudoHeader})
}

// UnmarshalBinary is an alias for ParsePacket.
func (p *Packet) UnmarshalBinary(data []byte) error {
	parsed, err := ParsePacket(data)
	if err != nil {
		return err
	}
	*p = *parsed
	return nil
}

// Unmarshal is an alias for UnmarshalBinary.
func (p *Packet) Unmarshal(data []byte) error { return p.UnmarshalBinary(data) }

func parsePacket(data []byte, opts parseOptions) (*Packet, error) {
	if len(data) < HIPHeaderLen {
		return nil, ErrPacketTruncated
	}
	if data[2]&0x80 != 0 {
		return nil, fmt.Errorf("%w: fixed P bit is set", ErrBadHeader)
	}
	version := data[3] >> 4
	if version != Version2 {
		return nil, fmt.Errorf("%w: got version %d", ErrBadVersion, version)
	}
	if data[3]&0x01 == 0 {
		return nil, fmt.Errorf("%w: fixed S bit is clear", ErrBadHeader)
	}
	if data[3]&0x0e != 0 {
		return nil, fmt.Errorf("%w: reserved header bits are non-zero", ErrBadHeader)
	}
	headerLen := int(data[1])
	if headerLen > 255 {
		return nil, fmt.Errorf("%w: Header Length %d", ErrBadHeader, headerLen)
	}
	total := (headerLen + 1) * 8
	if total < HIPHeaderLen {
		return nil, fmt.Errorf("%w: Header Length %d is below the fixed header", ErrBadHeader, headerLen)
	}
	if len(data) != total {
		if len(data) < total {
			return nil, fmt.Errorf("%w: header says %d bytes, got %d", ErrPacketTruncated, total, len(data))
		}
		return nil, fmt.Errorf("%w: trailing bytes: header says %d bytes, got %d", ErrBadPacket, total, len(data))
	}
	if !opts.skipChecksum {
		got := Checksum(data)
		if len(opts.pseudoHeader) != 0 {
			got = ChecksumWithPrefix(opts.pseudoHeader, data)
		}
		if got != 0 {
			return nil, ErrBadChecksum
		}
	}

	p := &Packet{
		NextHeader:   data[0],
		HeaderLength: data[1],
		PacketType:   PacketType(data[2] & 0x7f),
		Version:      version,
		Checksum:     binary.BigEndian.Uint16(data[4:6]),
		Controls:     binary.BigEndian.Uint16(data[6:8]),
	}
	if p.PacketType == 0 {
		return nil, fmt.Errorf("%w: reserved packet type zero", ErrBadHeader)
	}
	copy(p.SenderHIT[:], data[8:24])
	copy(p.ReceiverHIT[:], data[24:40])

	pos := HIPHeaderLen
	var last ParameterType
	haveLast := false
	for pos < total {
		if total-pos < 4 {
			return nil, fmt.Errorf("%w: truncated TLV header at offset %d", ErrPacketTruncated, pos)
		}
		typ := ParameterType(binary.BigEndian.Uint16(data[pos : pos+2]))
		length := int(binary.BigEndian.Uint16(data[pos+2 : pos+4]))
		contentEnd := pos + 4 + length
		paramEnd := align8(contentEnd-pos) + pos
		if contentEnd > total || paramEnd > total {
			return nil, fmt.Errorf("%w: parameter %d extends past packet", ErrPacketTruncated, typ)
		}
		if haveLast && typ <= last {
			return nil, fmt.Errorf("%w: %d follows %d", ErrParameterOrder, typ, last)
		}
		for i := contentEnd; i < paramEnd; i++ {
			if data[i] != 0 {
				return nil, fmt.Errorf("%w: parameter %d at offset %d", ErrParameterPadding, typ, i)
			}
		}
		value := append([]byte(nil), data[pos+4:contentEnd]...)
		p.Parameters = append(p.Parameters, Parameter{Type: typ, Value: value})
		last = typ
		haveLast = true
		pos = paramEnd
	}
	if pos != total {
		return nil, fmt.Errorf("%w: parameter walk ended at %d, expected %d", ErrBadPacket, pos, total)
	}
	return p, nil
}
