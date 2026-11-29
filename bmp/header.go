package bmp

import (
	"net"
	"time"
)

// BMP version implemented by this package. BMP v3 is defined in RFC 7854.
const Version3 uint8 = 3

// CommonHeaderLen is the fixed size in octets of the BMP common header.
const CommonHeaderLen = 6

// Message type codes carried in the BMP common header (RFC 7854 section 3).
const (
	MsgRouteMonitoring uint8 = 0
	MsgStatsReport     uint8 = 1
	MsgPeerDown        uint8 = 2
	MsgPeerUp          uint8 = 3
	MsgInitiation      uint8 = 4
	MsgTermination     uint8 = 5
)

// CommonHeader is the six-octet header prefixing every BMP message.
type CommonHeader struct {
	Version uint8
	Length  uint32
	Type    uint8
}

func decodeCommonHeader(b []byte) (CommonHeader, error) {
	if len(b) < CommonHeaderLen {
		return CommonHeader{}, ErrTruncated
	}
	ch := CommonHeader{
		Version: b[0],
		Length:  uint32(b[1])<<24 | uint32(b[2])<<16 | uint32(b[3])<<8 | uint32(b[4]),
		Type:    b[5],
	}
	if ch.Version != Version3 {
		return CommonHeader{}, ErrVersion
	}
	if ch.Length < CommonHeaderLen {
		return CommonHeader{}, ErrLength
	}
	if ch.Type > MsgTermination {
		return CommonHeader{}, ErrUnknownMessageType
	}
	return ch, nil
}

func encodeCommonHeader(buf []byte, length uint32, msgType uint8) {
	buf[0] = Version3
	buf[1] = byte(length >> 24)
	buf[2] = byte(length >> 16)
	buf[3] = byte(length >> 8)
	buf[4] = byte(length)
	buf[5] = msgType
}

// PeerHeaderLen is the fixed size in octets of the per-peer header
// (RFC 7854 section 3.2).
const PeerHeaderLen = 42

// Peer type codes.
const (
	PeerTypeGlobalInstance uint8 = 0
	PeerTypeRDInstance     uint8 = 1
	PeerTypeLocalInstance  uint8 = 2
	PeerTypeLocRIB         uint8 = 3
)

// Peer flags bit masks.
const (
	FlagV uint8 = 0x80 // V: Peer Address is IPv6 (RFC 7854).
	FlagL uint8 = 0x40 // L: 1 = Post-Policy Adj-RIB-In, 0 = Pre-Policy.
	FlagA uint8 = 0x20 // A: legacy 2-octet AS_PATH encoding.
	FlagF uint8 = 0x10 // F: Loc-RIB route was policy-filtered (RFC 7854).
	FlagO uint8 = 0x08 // O: Adj-RIB-Out route (RFC 8671).
)

// PeerFlags is the flag octet of the per-peer header.
type PeerFlags uint8

func (f PeerFlags) IPv6() bool         { return PeerFlags(f)&PeerFlags(FlagV) != 0 }
func (f PeerFlags) PostPolicy() bool   { return PeerFlags(f)&PeerFlags(FlagL) != 0 }
func (f PeerFlags) LegacyASPath() bool { return PeerFlags(f)&PeerFlags(FlagA) != 0 }
func (f PeerFlags) Filtered() bool     { return PeerFlags(f)&PeerFlags(FlagF) != 0 }
func (f PeerFlags) AdjRIBOut() bool    { return PeerFlags(f)&PeerFlags(FlagO) != 0 }
func (f PeerFlags) Reserved() uint8    { return uint8(f) & 0x07 }

// ViewType identifies one of the four RFC 7854/8671 route views.
type ViewType uint8

const (
	ViewPrePolicyIn  ViewType = 0
	ViewPostPolicyIn ViewType = 1
	ViewLocRIB       ViewType = 2
	ViewAdjRIBOut    ViewType = 3
)

// String returns the canonical name of the view.
func (v ViewType) String() string {
	switch v {
	case ViewPrePolicyIn:
		return "pre-policy-adj-rib-in"
	case ViewPostPolicyIn:
		return "post-policy-adj-rib-in"
	case ViewLocRIB:
		return "loc-rib"
	case ViewAdjRIBOut:
		return "adj-rib-out"
	default:
		return "unknown"
	}
}

// PeerDistinguisher is the eight-octet route distinguisher field.
type PeerDistinguisher [8]byte

// PeerHeader models the RFC 7854 per-peer header.
type PeerHeader struct {
	PeerType       uint8
	Flags          PeerFlags
	RD             PeerDistinguisher
	Address        net.IP
	AS             uint32
	BGPID          net.IP
	TimestampSec   uint32
	TimestampMicro uint32
}

// Timestamp converts the per-peer timestamp to a UTC time value.
func (p PeerHeader) Timestamp() time.Time {
	return time.Unix(int64(p.TimestampSec), int64(p.TimestampMicro)*1000).UTC()
}

// View resolves the route view encoded by peer type and the L/O/F flags.
func (p PeerHeader) View() (ViewType, error) {
	switch p.PeerType {
	case PeerTypeLocRIB:
		if p.Flags.AdjRIBOut() {
			return 0, ErrInvalidView
		}
		return ViewLocRIB, nil
	case PeerTypeGlobalInstance, PeerTypeRDInstance, PeerTypeLocalInstance:
		switch {
		case p.Flags.AdjRIBOut():
			if p.Flags.PostPolicy() || p.Flags.Filtered() {
				return 0, ErrInvalidFlags
			}
			return ViewAdjRIBOut, nil
		case p.Flags.PostPolicy():
			if p.Flags.Filtered() {
				return 0, ErrInvalidFlags
			}
			return ViewPostPolicyIn, nil
		default:
			if p.Flags.Filtered() {
				return 0, ErrInvalidFlags
			}
			return ViewPrePolicyIn, nil
		}
	default:
		return 0, ErrUnknownPeerType
	}
}

// PeerKey uniquely identifies a BMP peer across its route views.
type PeerKey struct {
	RD      PeerDistinguisher
	Address [16]byte
	AS      uint32
}

// Key derives the canonical (PeerDistinguisher, PeerAddress, PeerAS) key.
func (p PeerHeader) Key() PeerKey {
	k := PeerKey{RD: p.RD, AS: p.AS}
	addr := p.Address.To16()
	if addr != nil {
		copy(k.Address[:], addr)
	}
	return k
}

func decodePeerHeader(b []byte) (PeerHeader, error) {
	if len(b) < PeerHeaderLen {
		return PeerHeader{}, ErrTruncated
	}
	ph := PeerHeader{
		PeerType:       b[0],
		Flags:          PeerFlags(b[1]),
		TimestampSec:   be.Uint32(b[34:38]),
		TimestampMicro: be.Uint32(b[38:42]),
	}
	copy(ph.RD[:], b[2:10])
	if ph.PeerType > PeerTypeLocRIB {
		return PeerHeader{}, ErrUnknownPeerType
	}
	if ph.Flags.Reserved() != 0 {
		return PeerHeader{}, ErrInvalidFlags
	}
	if ph.Flags.IPv6() {
		ph.Address = net.IP(append([]byte(nil), b[10:26]...))
	} else {
		// IPv4 peer addresses occupy the last four octets.
		if !allZero(b[10:22]) {
			return PeerHeader{}, ErrInvalidFlags
		}
		ph.Address = net.IPv4(b[22], b[23], b[24], b[25]).To4()
	}
	ph.AS = be.Uint32(b[26:30])
	ph.BGPID = net.IPv4(b[30], b[31], b[32], b[33]).To4()

	if ph.PeerType == PeerTypeLocRIB {
		// Loc-RIB reports use fixed placeholder peer fields.
		if ph.RD != (PeerDistinguisher{}) || ph.AS != 0 ||
			!ph.BGPID.Equal(net.IPv4zero) || !ph.Address.Equal(net.IPv4zero) ||
			ph.Flags.AdjRIBOut() {
			return PeerHeader{}, ErrInvalidFlags
		}
	}
	if _, err := ph.View(); err != nil {
		return PeerHeader{}, err
	}
	return ph, nil
}

func (p PeerHeader) encode(buf []byte) error {
	if len(buf) < PeerHeaderLen {
		return ErrTruncated
	}
	for i := range buf[:PeerHeaderLen] {
		buf[i] = 0
	}
	buf[0] = p.PeerType
	buf[1] = uint8(p.Flags)
	copy(buf[2:10], p.RD[:])
	if p.Flags.IPv6() {
		addr := p.Address.To16()
		if addr == nil {
			return ErrInvalidFlags
		}
		copy(buf[10:26], addr)
	} else {
		v4 := p.Address.To4()
		if v4 == nil {
			return ErrInvalidFlags
		}
		copy(buf[22:26], v4)
	}
	be.PutUint32(buf[26:30], p.AS)
	bgpid := p.BGPID.To4()
	if bgpid == nil {
		return ErrInvalidFlags
	}
	copy(buf[30:34], bgpid)
	be.PutUint32(buf[34:38], p.TimestampSec)
	be.PutUint32(buf[38:42], p.TimestampMicro)
	return nil
}

func allZero(b []byte) bool {
	for _, x := range b {
		if x != 0 {
			return false
		}
	}
	return true
}
