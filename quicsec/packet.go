package quicsec

import (
	"encoding/binary"
	"errors"
)

// Long header packet types (RFC 9000 section 17.2).
const (
	PacketInitial        = 0
	PacketZeroRTT        = 1
	PacketHandshake      = 2
	PacketRetry          = 3
	PacketVersionNeg     = -1 // Version Negotiation (version field 0)
	PacketShortHeader    = -2 // 1-RTT short header (RFC 9000 section 17.3)
	PacketUnknownVersion = -3 // long header carrying an unsupported version
)

// QUIC version numbers referenced by this package.
const (
	VersionNegotiation uint32 = 0x00000000
	Version1           uint32 = 0x00000001
	Version2           uint32 = 0x6b3343cf // RFC 9369
)

// MinInitialDatagram is the smallest UDP payload an Initial packet is
// allowed to occupy (RFC 9000 section 14.1).
const MinInitialDatagram = 1200

// MaxConnectionIDLen is the maximum connection ID length in bytes.
const MaxConnectionIDLen = 20

// Sentinel errors returned by the parsers. Wrapped contextual errors may be
// tested with errors.Is.
var (
	ErrTruncated          = errors.New("quicsec: truncated packet payload")
	ErrFixedBit           = errors.New("quicsec: fixed bit not set")
	ErrReservedBits       = errors.New("quicsec: reserved bits must be zero")
	ErrConnectionIDLen    = errors.New("quicsec: invalid connection ID length")
	ErrPacketTooShort     = errors.New("quicsec: Initial datagram shorter than 1200 bytes")
	ErrLengthMismatch     = errors.New("quicsec: Length field does not match remaining payload")
	ErrIllegalPacketType  = errors.New("quicsec: illegal long header packet type")
	ErrShortHeader        = errors.New("quicsec: not a long header packet")
	ErrVersionNegotiation = errors.New("quicsec: malformed version negotiation packet")
)

// Header is the result of parsing one QUIC packet from the start of a UDP
// datagram. Long is true for long header packets.
type Header struct {
	Long         bool
	Type         int
	Version      uint32 // long header only
	FixedBit     bool
	Reserved     byte // low two bits of the first byte (long header); low two bits of the 1-RTT byte
	DCID         []byte
	SCID         []byte
	Token        []byte // Initial packets only
	PacketNum    []byte // up to 4 bytes of raw packet number (long Initial/Handshake/0-RTT and 1-RTT)
	HeaderLen    int    // total bytes consumed by the header up to (not including) the packet number
	PacketNumLen int    // length of the encoded packet number (0 when absent/unknown)
	Length       uint64 // long header Length value (0 for Retry/VN/short)
	PayloadLen   int    // bytes following the parsed header, as actually present
}

// LongHeader describes a parsed long header packet other than Version
// Negotiation (use ParseVersionNegotiation for that).
type LongHeader struct {
	Type         byte
	Version      uint32
	FixedBit     bool
	Reserved     byte
	DCID         []byte
	SCID         []byte
	Token        []byte
	Length       uint64
	PacketNumber []byte
	HeaderLen    int // bytes before the packet number (includes Length/token/CID fields)
	PayloadLen   int // remaining bytes in datagram after HeaderLen+PacketNumber
}

// IsInitial reports whether h is an Initial packet.
func (h *LongHeader) IsInitial() bool { return h.Type == PacketInitial }

func readCID(b []byte) (cid []byte, rest []byte, err error) {
	if len(b) == 0 {
		return nil, nil, ErrTruncated
	}
	l := int(b[0])
	if l > MaxConnectionIDLen {
		return nil, nil, ErrConnectionIDLen
	}
	b = b[1:]
	if len(b) < l {
		return nil, nil, ErrTruncated
	}
	return b[:l:l], b[l:], nil
}

// ParseLongHeader parses a long header packet (Initial, 0-RTT, Handshake or
// Retry) from the beginning of datagram, which is the full UDP payload.
//
// It enforces the fixed bit, zero reserved bits for QUIC v1/v2, 0-20 byte
// connection IDs, the declared Length field, packet-number presence, the
// Retry integrity-tag space and the Initial >= 1200 byte datagram floor.
// Version Negotiation packets (version 0) are reported via ErrVersionNegotiation;
// parse them with ParseVersionNegotiation.
func ParseLongHeader(datagram []byte) (*LongHeader, error) {
	if len(datagram) == 0 || datagram[0]&0x80 == 0 {
		return nil, ErrShortHeader
	}
	first := datagram[0]
	if first&0x40 == 0 {
		return nil, ErrFixedBit
	}
	packetType := (first >> 4) & 0x03
	reserved := first & 0x0c

	if len(datagram) < 5 {
		return nil, ErrTruncated
	}
	version := binary.BigEndian.Uint32(datagram[1:5])
	if version == VersionNegotiation {
		return nil, ErrVersionNegotiation
	}
	// RFC 9000 section 17.2: the two reserved bits are only meaningful for
	// the protocol versions that define them.
	if (version == Version1 || version == Version2) && reserved != 0 {
		return nil, ErrReservedBits
	}

	h := &LongHeader{
		Type:     packetType,
		Version:  version,
		FixedBit: true,
		Reserved: reserved,
	}

	rest := datagram[5:]
	dcid, rest, err := readCID(rest)
	if err != nil {
		return nil, err
	}
	h.DCID = dcid
	scid, rest, err := readCID(rest)
	if err != nil {
		return nil, err
	}
	h.SCID = scid

	switch packetType {
	case PacketInitial:
		tokenLen, n, err := DecodeVarInt(rest)
		if err != nil {
			return nil, err
		}
		rest = rest[n:]
		if uint64(len(rest)) < tokenLen {
			return nil, ErrTruncated
		}
		if tokenLen > 0 {
			h.Token = rest[:tokenLen:tokenLen]
		}
		rest = rest[tokenLen:]
		length, n, err := DecodeVarInt(rest)
		if err != nil {
			return nil, err
		}
		h.Length = length
		rest = rest[n:]
		h.HeaderLen = len(datagram) - len(rest)
		if err := checkLengthAndPacketNumber(h, rest); err != nil {
			return nil, err
		}
		// RFC 9000 section 14.1: every Initial datagram is at least 1200
		// bytes. The check applies to the whole UDP payload, including
		// padding and coalesced packets.
		if len(datagram) < MinInitialDatagram {
			return nil, ErrPacketTooShort
		}
		return h, nil

	case PacketZeroRTT:
		length, n, err := DecodeVarInt(rest)
		if err != nil {
			return nil, err
		}
		h.Length = length
		rest = rest[n:]
		h.HeaderLen = len(datagram) - len(rest)
		if err := checkLengthAndPacketNumber(h, rest); err != nil {
			return nil, err
		}
		return h, nil

	case PacketHandshake:
		length, n, err := DecodeVarInt(rest)
		if err != nil {
			return nil, err
		}
		h.Length = length
		rest = rest[n:]
		h.HeaderLen = len(datagram) - len(rest)
		if err := checkLengthAndPacketNumber(h, rest); err != nil {
			return nil, err
		}
		return h, nil

	case PacketRetry:
		// Retry has no Length or packet number. The remainder is the
		// Retry Token followed by a 16-byte Retry Integrity Tag.
		h.HeaderLen = len(datagram) - len(rest)
		if len(rest) < 16 {
			return nil, ErrTruncated
		}
		h.PayloadLen = len(rest)
		return h, nil

	default:
		return nil, ErrIllegalPacketType
	}
}

func checkLengthAndPacketNumber(h *LongHeader, rest []byte) error {
	if h.Length < 1 || uint64(len(rest)) < h.Length {
		return ErrLengthMismatch
	}
	// The packet number is encoded in 1-4 bytes; its length is carried in
	// the first byte of the (encrypted) packet payload and must be present.
	pnLen := int(rest[0]&0x03) + 1
	if h.Length < uint64(pnLen) || pnLen > 4 {
		return ErrLengthMismatch
	}
	h.PacketNumber = rest[:pnLen:pnLen]
	h.PayloadLen = int(h.Length) - pnLen
	return nil
}

// ShortHeader describes a parsed 1-RTT short header packet (RFC 9000
// section 17.3).
type ShortHeader struct {
	FixedBit        bool
	SpinBit         bool
	Reserved        byte
	KeyPhase        bool
	DCID            []byte
	PacketNumber    []byte
	HeaderLen       int // bytes before the packet number (flags + DCID)
	PacketNumberLen int
}

// ParseShortHeader parses a 1-RTT short header. dcidLen is the length of the
// destination connection ID used by this connection; it must be 0-20. The
// fixed bit (0x40) must be set and the two reserved bits must be zero.
func ParseShortHeader(datagram []byte, dcidLen int) (*ShortHeader, error) {
	if dcidLen < 0 || dcidLen > MaxConnectionIDLen {
		return nil, ErrConnectionIDLen
	}
	if len(datagram) == 0 {
		return nil, ErrTruncated
	}
	first := datagram[0]
	if first&0x80 != 0 {
		return nil, ErrShortHeader
	}
	if first&0x40 == 0 {
		return nil, ErrFixedBit
	}
	reserved := first & 0x0c
	if reserved != 0 {
		return nil, ErrReservedBits
	}
	if len(datagram) < 1+dcidLen+1 {
		return nil, ErrTruncated
	}
	h := &ShortHeader{
		FixedBit: true,
		SpinBit:  first&0x20 != 0,
		Reserved: reserved,
		KeyPhase: first&0x04 != 0,
		DCID:     datagram[1 : 1+dcidLen : 1+dcidLen],
	}
	pnByte := datagram[1+dcidLen]
	pnLen := int(pnByte&0x03) + 1
	if len(datagram) < 1+dcidLen+pnLen {
		return nil, ErrTruncated
	}
	h.PacketNumberLen = pnLen
	h.PacketNumber = datagram[1+dcidLen : 1+dcidLen+pnLen]
	h.HeaderLen = 1 + dcidLen
	return h, nil
}

// ParsePacket dispatches on the header form bit. Version Negotiation packets
// are returned with Type == PacketVersionNeg and no further structural
// validation; call ParseVersionNegotiation for that. Short header packets
// require dcidLen.
func ParsePacket(datagram []byte, dcidLen int) (*Header, error) {
	if len(datagram) == 0 {
		return nil, ErrTruncated
	}
	if datagram[0]&0x80 == 0 {
		sh, err := ParseShortHeader(datagram, dcidLen)
		if err != nil {
			return nil, err
		}
		return &Header{
			Long:         false,
			Type:         PacketShortHeader,
			FixedBit:     sh.FixedBit,
			Reserved:     sh.Reserved,
			DCID:         sh.DCID,
			PacketNum:    sh.PacketNumber,
			HeaderLen:    sh.HeaderLen,
			PacketNumLen: sh.PacketNumberLen,
			PayloadLen:   len(datagram) - sh.HeaderLen - sh.PacketNumberLen,
		}, nil
	}

	if len(datagram) >= 5 && binary.BigEndian.Uint32(datagram[1:5]) == VersionNegotiation {
		vn, err := ParseVersionNegotiation(datagram)
		if err != nil {
			return nil, err
		}
		return &Header{
			Long:       true,
			Type:       PacketVersionNeg,
			FixedBit:   datagram[0]&0x40 != 0,
			DCID:       vn.DCID,
			SCID:       vn.SCID,
			HeaderLen:  len(datagram),
			PayloadLen: 0,
		}, nil
	}

	lg, err := ParseLongHeader(datagram)
	if err != nil {
		return nil, err
	}
	return &Header{
		Long:         true,
		Type:         int(lg.Type),
		Version:      lg.Version,
		FixedBit:     lg.FixedBit,
		Reserved:     lg.Reserved,
		DCID:         lg.DCID,
		SCID:         lg.SCID,
		Token:        lg.Token,
		PacketNum:    lg.PacketNumber,
		HeaderLen:    lg.HeaderLen,
		PacketNumLen: len(lg.PacketNumber),
		Length:       lg.Length,
		PayloadLen:   lg.PayloadLen,
	}, nil
}
