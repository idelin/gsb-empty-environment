// Package lacp implements a zero-external-dependency IEEE 802.1AX (LACP)
// control-plane state machine and LACPDU binary codec.
//
// The package models the four cooperating machines described by the standard:
// the per-port Receive (RX) machine, the Periodic Transmission machine, the
// Selection Logic and the coupled Multiplexer (MUX) machine, together with the
// fixed 110-octet LACPDU wire format.
package lacp

import (
	"encoding/binary"
	"errors"
	"fmt"
)

// LACPDUSize is the fixed on-the-wire LACPDU size: 61 octets of protocol data
// (subtype/version, Actor TLV, Partner TLV, Collector TLV and Terminator TLV)
// followed by 49 octets of zero padding, as carried in an IEEE 802.3 Slow
// Protocols frame.
const LACPDUSize = 110

const (
	subtypeLACP byte = 0x01
	versionLACP byte = 0x01
)

// TLV type identifiers carried in an LACPDU.
const (
	TLVTerminator    byte = 0x00
	TLVActorInfo     byte = 0x01
	TLVPartnerInfo   byte = 0x02
	TLVCollectorInfo byte = 0x03
)

const (
	infoTLVLength      = 20
	collectorTLVLength = 16
)

// Offsets of the fixed LACPDU fields (all multibyte integers are big endian).
const (
	offSubtype       = 0
	offVersion       = 1
	offActorTLV      = 2
	offPartnerTLV    = 22
	offCollectorTLV  = 42
	offTerminatorTLV = 58
	offPadding       = 61
)

// State is the single-octet LACP state flags field. Bit assignments follow
// IEEE 802.1AX Figure 6-13.
type State uint8

const (
	// StateActivity is the LACP_Activity flag (active vs. passive).
	StateActivity State = 1 << iota
	// StateTimeout is the LACP_Timeout flag (short vs. long timeout).
	StateTimeout
	// StateAggregation is the Aggregation flag (aggregatable vs. individual).
	StateAggregation
	// StateSync is the Synchronization flag.
	StateSync
	// StateCollecting is the Collecting flag.
	StateCollecting
	// StateDistributing is the Distributing flag.
	StateDistributing
	// StateDefaulted is the Defaulted flag.
	StateDefaulted
	// StateExpired is the Expired flag.
	StateExpired
)

// Has reports whether all flags in f are set.
func (s State) Has(f State) bool { return s&f == f }

// Set returns the state with f set.
func (s State) Set(f State) State { return s | f }

// Clear returns the state with f cleared.
func (s State) Clear(f State) State { return s &^ f }

// InfoTLV models the 20-octet Actor Information / Partner Information TLV.
type InfoTLV struct {
	SystemPriority uint16
	System         [6]byte
	Key            uint16
	PortPriority   uint16
	PortNumber     uint16
	State          State
}

// LACPDU is the decoded representation of an IEEE 802.1AX LACPDU. The fixed
// TLV headers, reserved fields and trailing padding are handled by the codec.
type LACPDU struct {
	Actor             InfoTLV
	Partner           InfoTLV
	CollectorMaxDelay uint16
}

// MarshalBinary encodes the LACPDU into exactly LACPDUSize octets.
func (p *LACPDU) MarshalBinary() ([]byte, error) {
	buf := make([]byte, LACPDUSize)
	buf[offSubtype] = subtypeLACP
	buf[offVersion] = versionLACP
	putInfoTLV(buf[offActorTLV:offActorTLV+infoTLVLength], TLVActorInfo, &p.Actor)
	putInfoTLV(buf[offPartnerTLV:offPartnerTLV+infoTLVLength], TLVPartnerInfo, &p.Partner)

	buf[offCollectorTLV] = TLVCollectorInfo
	binary.BigEndian.PutUint16(buf[offCollectorTLV+1:offCollectorTLV+3], collectorTLVLength)
	binary.BigEndian.PutUint16(buf[offCollectorTLV+3:offCollectorTLV+5], p.CollectorMaxDelay)
	// Collector reserved octets, Terminator TLV and padding are already zero.
	return buf, nil
}

// UnmarshalBinary strictly decodes a 110-octet LACPDU, rejecting frames whose
// subtype/version, TLV headers, reserved octets, Terminator TLV or padding do
// not conform to IEEE 802.1AX.
func (p *LACPDU) UnmarshalBinary(b []byte) error {
	if len(b) != LACPDUSize {
		return fmt.Errorf("lacp: LACPDU length %d, want %d", len(b), LACPDUSize)
	}
	if b[offSubtype] != subtypeLACP {
		return fmt.Errorf("lacp: invalid Slow Protocols subtype 0x%02x, want 0x01", b[offSubtype])
	}
	if b[offVersion] != versionLACP {
		return fmt.Errorf("lacp: unsupported LACP version 0x%02x, want 0x01", b[offVersion])
	}
	if err := getInfoTLV(b[offActorTLV:offActorTLV+infoTLVLength], TLVActorInfo, &p.Actor); err != nil {
		return fmt.Errorf("lacp: actor TLV: %w", err)
	}
	if err := getInfoTLV(b[offPartnerTLV:offPartnerTLV+infoTLVLength], TLVPartnerInfo, &p.Partner); err != nil {
		return fmt.Errorf("lacp: partner TLV: %w", err)
	}

	c := b[offCollectorTLV : offCollectorTLV+collectorTLVLength]
	if c[0] != TLVCollectorInfo {
		return fmt.Errorf("lacp: invalid collector TLV type 0x%02x", c[0])
	}
	if n := binary.BigEndian.Uint16(c[1:3]); n != collectorTLVLength {
		return fmt.Errorf("lacp: collector TLV length %d, want %d", n, collectorTLVLength)
	}
	if err := checkZeros(c[5:], "collector TLV reserved"); err != nil {
		return err
	}
	p.CollectorMaxDelay = binary.BigEndian.Uint16(c[3:5])

	if err := checkZeros(b[offTerminatorTLV:offPadding], "terminator TLV"); err != nil {
		return err
	}
	if err := checkZeros(b[offPadding:], "padding"); err != nil {
		return err
	}
	return nil
}

// ParseLACPDU decodes a raw frame into a LACPDU.
func ParseLACPDU(b []byte) (*LACPDU, error) {
	var p LACPDU
	if err := p.UnmarshalBinary(b); err != nil {
		return nil, err
	}
	return &p, nil
}

var errReservedNonZero = errors.New("reserved field is non-zero")

func checkZeros(b []byte, name string) error {
	for _, o := range b {
		if o != 0 {
			return fmt.Errorf("lacp: %s: %w", name, errReservedNonZero)
		}
	}
	return nil
}

func putInfoTLV(b []byte, tlvType byte, t *InfoTLV) {
	b[0] = tlvType
	binary.BigEndian.PutUint16(b[1:3], infoTLVLength)
	binary.BigEndian.PutUint16(b[3:5], t.SystemPriority)
	copy(b[5:11], t.System[:])
	binary.BigEndian.PutUint16(b[11:13], t.Key)
	binary.BigEndian.PutUint16(b[13:15], t.PortPriority)
	binary.BigEndian.PutUint16(b[15:17], t.PortNumber)
	b[17] = byte(t.State)
	// b[18:20] are reserved zero octets.
}

func getInfoTLV(b []byte, wantType byte, t *InfoTLV) error {
	if b[0] != wantType {
		return fmt.Errorf("invalid TLV type 0x%02x, want 0x%02x", b[0], wantType)
	}
	if n := binary.BigEndian.Uint16(b[1:3]); n != infoTLVLength {
		return fmt.Errorf("TLV length %d, want %d", n, infoTLVLength)
	}
	if err := checkZeros(b[18:20], "reserved"); err != nil {
		return err
	}
	t.SystemPriority = binary.BigEndian.Uint16(b[3:5])
	copy(t.System[:], b[5:11])
	t.Key = binary.BigEndian.Uint16(b[11:13])
	t.PortPriority = binary.BigEndian.Uint16(b[13:15])
	t.PortNumber = binary.BigEndian.Uint16(b[15:17])
	t.State = State(b[17])
	return nil
}
