package hip

import (
	"bytes"
	"encoding/binary"
	"errors"
	"testing"
)

func TestPacketRoundTripAndFixedHeader(t *testing.T) {
	sender, _ := ParseHIT("20010021000000000000000000000001")
	receiver, _ := ParseHIT("20010021000000000000000000000002")
	p := NewPacket(PacketI1, sender, receiver)
	p.Controls = ControlOriginator
	p.SetParameter(ParamHITSuiteList, []byte{HITSuiteECDSA_P256_SHA256})

	wire, err := p.Marshal()
	if err != nil {
		t.Fatal(err)
	}
	if len(wire) != 48 {
		t.Fatalf("wire length = %d, want 48", len(wire))
	}
	if wire[0] != IPv6NoNextHeader {
		t.Fatalf("Next Header = %d", wire[0])
	}
	if wire[1] != 5 {
		t.Fatalf("Header Length = %d, want 5", wire[1])
	}
	if wire[2]&0x80 != 0 || wire[2]&0x7f != byte(PacketI1) {
		t.Fatalf("fixed P/type byte = %#x", wire[2])
	}
	if wire[3] != 0x21 {
		t.Fatalf("Version/S byte = %#x, want 0x21", wire[3])
	}
	if ControlOriginator != 0x8000 || ControlAnonymous != 0x4000 {
		t.Fatalf("control bit numbering is not MSB-first")
	}
	if Checksum(wire) != 0 {
		t.Fatalf("checksum does not validate")
	}
	if got := binary.BigEndian.Uint16(wire[6:8]); got != ControlOriginator {
		t.Fatalf("controls = %#x", got)
	}
	if !bytes.Equal(wire[8:24], sender[:]) || !bytes.Equal(wire[24:40], receiver[:]) {
		t.Fatalf("HIT fields are not at the fixed offsets")
	}

	parsed, err := ParsePacket(wire)
	if err != nil {
		t.Fatal(err)
	}
	if parsed.PacketType != PacketI1 || parsed.Version != Version2 || parsed.Controls != ControlOriginator {
		t.Fatalf("parsed packet = %+v", parsed)
	}
	if !bytes.Equal(parsed.SenderHIT[:], sender[:]) || !bytes.Equal(parsed.ReceiverHIT[:], receiver[:]) {
		t.Fatalf("parsed HIT mismatch")
	}
	if got, ok := parsed.ParamValue(ParamHITSuiteList); !ok || !bytes.Equal(got, []byte{HITSuiteECDSA_P256_SHA256}) {
		t.Fatalf("parsed parameter = %v, %v", got, ok)
	}
}

func craftPacket(sender, receiver HIT, params []Parameter) ([]byte, error) {
	var body bytes.Buffer
	for _, param := range params {
		b, err := param.Marshal()
		if err != nil {
			return nil, err
		}
		body.Write(b)
	}
	total := HIPHeaderLen + body.Len()
	out := make([]byte, total)
	out[0] = IPv6NoNextHeader
	out[1] = uint8(total/8 - 1)
	out[2] = byte(PacketR1)
	out[3] = 0x21
	copy(out[8:24], sender[:])
	copy(out[24:40], receiver[:])
	copy(out[40:], body.Bytes())
	binary.BigEndian.PutUint16(out[4:6], Checksum(out))
	return out, nil
}

func TestParameterOrderIsStrict(t *testing.T) {
	sender, _ := ParseHIT("20010021000000000000000000000001")
	receiver, _ := ParseHIT("20010021000000000000000000000002")
	params := []Parameter{
		NewParameter(ParamPuzzle, make([]byte, 12)),
		NewParameter(ParamR1Counter, make([]byte, 12)),
	}
	raw, err := craftPacket(sender, receiver, params)
	if err != nil {
		t.Fatal(err)
	}
	if _, err := ParsePacket(raw); !errors.Is(err, ErrParameterOrder) {
		t.Fatalf("reverse-order parse error = %v, want %v", err, ErrParameterOrder)
	}

	duplicate := []Parameter{
		NewParameter(ParamR1Counter, make([]byte, 12)),
		NewParameter(ParamR1Counter, make([]byte, 12)),
	}
	raw, err = craftPacket(sender, receiver, duplicate)
	if err != nil {
		t.Fatal(err)
	}
	if _, err := ParsePacket(raw); !errors.Is(err, ErrParameterOrder) {
		t.Fatalf("duplicate-type parse error = %v, want %v", err, ErrParameterOrder)
	}

	p := NewPacket(PacketR1, sender, receiver)
	p.Parameters = params
	if _, err := p.Marshal(); !errors.Is(err, ErrParameterOrder) {
		t.Fatalf("marshal reverse-order error = %v", err)
	}
}

func TestParameterPaddingMustBeZero(t *testing.T) {
	sender, _ := ParseHIT("20010021000000000000000000000001")
	receiver, _ := ParseHIT("20010021000000000000000000000002")
	param := NewParameter(ParamHostID, []byte{1, 2, 3, 4, 5})
	raw, err := craftPacket(sender, receiver, []Parameter{param})
	if err != nil {
		t.Fatal(err)
	}
	start := 40 + 4 + 5
	raw[start] = 0x7f
	binary.BigEndian.PutUint16(raw[4:6], 0)
	binary.BigEndian.PutUint16(raw[4:6], Checksum(raw))
	if _, err := ParsePacket(raw); !errors.Is(err, ErrParameterPadding) {
		t.Fatalf("non-zero padding error = %v, want %v", err, ErrParameterPadding)
	}
}

func TestPacketChecksumAndTruncation(t *testing.T) {
	sender, _ := ParseHIT("20010021000000000000000000000001")
	receiver, _ := ParseHIT("20010021000000000000000000000002")
	p := NewPacket(PacketI1, sender, receiver)
	p.SetParameter(ParamHITSuiteList, []byte{HITSuiteECDSA_P256_SHA256})
	raw, err := p.Marshal()
	if err != nil {
		t.Fatal(err)
	}
	bad := append([]byte(nil), raw...)
	bad[10] ^= 1
	if _, err := ParsePacket(bad); !errors.Is(err, ErrBadChecksum) {
		t.Fatalf("checksum error = %v", err)
	}
	if _, err := ParsePacketUnchecked(bad); err != nil {
		t.Fatalf("unchecked parser rejected structurally valid bytes: %v", err)
	}
	if _, err := ParsePacket(raw[:len(raw)-8]); !errors.Is(err, ErrPacketTruncated) {
		t.Fatalf("truncation error = %v", err)
	}
	if _, err := ParsePacket(append(raw, 0)); !errors.Is(err, ErrBadPacket) {
		t.Fatalf("trailing byte error = %v", err)
	}
}

func TestFixedHeaderFlagsAreEnforced(t *testing.T) {
	sender := HIT{1}
	receiver := HIT{2}
	p := NewPacket(PacketI1, sender, receiver)
	wire, err := p.Marshal()
	if err != nil {
		t.Fatal(err)
	}
	cases := []struct {
		name string
		idx  int
		set  byte
		want error
	}{
		{"fixed P bit", 2, 0x80, ErrBadHeader},
		{"version", 3, 0x11, ErrBadVersion},
		{"fixed S bit", 3, 0x20, ErrBadHeader},
		{"reserved", 3, 0x23, ErrBadHeader},
	}
	for _, tc := range cases {
		bad := append([]byte(nil), wire...)
		bad[tc.idx] = tc.set
		putChecksum(bad)
		if _, err := ParsePacket(bad); !errors.Is(err, tc.want) {
			t.Fatalf("%s: error = %v, want %v", tc.name, err, tc.want)
		}
	}
	badType := append([]byte(nil), wire...)
	badType[2] = 0
	putChecksum(badType)
	if _, err := ParsePacket(badType); !errors.Is(err, ErrBadHeader) {
		t.Fatalf("reserved packet type error = %v", err)
	}
}

func TestTLVLengthPastPacketIsRejected(t *testing.T) {
	sender := HIT{1}
	receiver := HIT{2}
	raw, err := craftPacket(sender, receiver, []Parameter{NewParameter(ParamPuzzle, make([]byte, 12))})
	if err != nil {
		t.Fatal(err)
	}
	binary.BigEndian.PutUint16(raw[42:44], 0xffff)
	putChecksum(raw)
	if _, err := ParsePacket(raw); !errors.Is(err, ErrPacketTruncated) {
		t.Fatalf("oversized TLV error = %v", err)
	}
}

func TestHostIDMustBindSenderHIT(t *testing.T) {
	alice, err := GenerateHostIdentity()
	if err != nil {
		t.Fatal(err)
	}
	bob, err := GenerateHostIdentity()
	if err != nil {
		t.Fatal(err)
	}
	if _, err := VerifyHostIDBinding(alice.HostID, alice.HIT); err != nil {
		t.Fatalf("valid binding rejected: %v", err)
	}
	if _, err := VerifyHostIDBinding(alice.HostID, bob.HIT); !errors.Is(err, ErrBadHIT) {
		t.Fatalf("wrong-HIT binding error = %v, want %v", err, ErrBadHIT)
	}
	bad := append([]byte(nil), alice.HostID...)
	bad[0] = 0xff
	if _, err := ParseHostID(bad); !errors.Is(err, ErrBadHostID) {
		t.Fatalf("bad HOST_ID error = %v", err)
	}
}

func TestORCHIDv2Layout(t *testing.T) {
	id, err := GenerateHostIdentity()
	if err != nil {
		t.Fatal(err)
	}
	if err := ValidateORCHIDv2(id.HIT, HITSuiteECDSA_P256_SHA256); err != nil {
		t.Fatal(err)
	}
	prefix := binary.BigEndian.Uint32(id.HIT[:4])
	if prefix != 0x20010021 {
		t.Fatalf("ORCHID prefix = %#x, want 0x20010021", prefix)
	}
	key, err := EncodePublicKey(id.PublicKey)
	if err != nil {
		t.Fatal(err)
	}
	want, err := DeriveORCHIDv2(key, HITSuiteECDSA_P256_SHA256)
	if err != nil {
		t.Fatal(err)
	}
	if !bytes.Equal(id.HIT[:], want[:]) {
		t.Fatalf("HIT does not match ORCHIDv2 derivation")
	}
}

func TestParameterBoundaries(t *testing.T) {
	sender := HIT{1}
	receiver := HIT{2}
	p := NewPacket(PacketR1, sender, receiver)
	p.SetParameter(ParamPuzzle, make([]byte, 12))
	p.SetParameter(ParamSolution, make([]byte, 20))
	p.SetParameter(ParamHostID, make([]byte, 66))
	wire, err := p.Marshal()
	if err != nil {
		t.Fatal(err)
	}
	parsed, err := ParsePacket(wire)
	if err != nil {
		t.Fatal(err)
	}
	for _, want := range []struct {
		t ParameterType
		n int
	}{
		{ParamPuzzle, 12},
		{ParamSolution, 20},
		{ParamHostID, 66},
	} {
		param, ok := parsed.Param(want.t)
		if !ok || len(param.Value) != want.n {
			t.Fatalf("param %d length = %d, want %d", want.t, len(param.Value), want.n)
		}
	}
}

func TestPseudoHeaderChecksum(t *testing.T) {
	sender, _ := ParseHIT("20010021000000000000000000000001")
	receiver, _ := ParseHIT("20010021000000000000000000000002")
	p := NewPacket(PacketI1, sender, receiver)
	p.SetParameter(ParamHITSuiteList, []byte{HITSuiteECDSA_P256_SHA256})
	plain, err := p.Marshal()
	if err != nil {
		t.Fatal(err)
	}
	src := [16]byte{1}
	dst := [16]byte{2}
	prefix, err := IPv6PseudoHeader(src, dst, len(plain))
	if err != nil {
		t.Fatal(err)
	}
	wire, err := p.MarshalWithPseudoHeader(prefix)
	if err != nil {
		t.Fatal(err)
	}
	if _, err := ParsePacket(wire); !errors.Is(err, ErrBadChecksum) {
		t.Fatalf("packet-only parser accepted pseudo-header checksum: %v", err)
	}
	if _, err := ParsePacketWithPseudoHeader(wire, prefix); err != nil {
		t.Fatalf("pseudo-header checksum rejected: %v", err)
	}
}
