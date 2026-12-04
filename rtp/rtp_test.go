package rtp

import (
	"bytes"
	"errors"
	"testing"
)

func buildSampleRTP(t *testing.T) *Packet {
	t.Helper()
	extData := []Extension{
		{ID: 1, Data: []byte{0xAA}},
		{ID: 14, Data: bytes.Repeat([]byte{0x55}, 16)},
	}
	return &Packet{
		Version:         2,
		Padding:         true,
		Extension:       true,
		Marker:          true,
		PayloadType:     96,
		SequenceNumber:  0xFFFF,
		Timestamp:       0x12345678,
		SSRC:            0xDEADBEEF,
		CSRC:            []uint32{0x01020304, 0x05060708},
		Extensions:      extData,
		ExtensionFormat: ExtensionFormatOneByte,
		Payload:         []byte("hello-rtp-payload"),
		PaddingSize:     3,
	}
}

func TestRTPHeaderRoundTrip(t *testing.T) {
	p := buildSampleRTP(t)
	wire, err := p.Marshal()
	if err != nil {
		t.Fatalf("Marshal: %v", err)
	}
	// Fixed first byte: V=2, P=1, X=1, CC=2 -> 0xB2.
	if wire[0] != 0xB2 {
		t.Fatalf("byte0 = 0x%02x, want 0xB2", wire[0])
	}
	// Marker + PT 96 -> 0xE0.
	if wire[1] != 0xE0 {
		t.Fatalf("byte1 = 0x%02x, want 0xE0", wire[1])
	}
	if wire[len(wire)-1] != 3 {
		t.Fatalf("last byte = %d, want padding count 3", wire[len(wire)-1])
	}

	got, err := UnmarshalPacket(wire)
	if err != nil {
		t.Fatalf("Unmarshal: %v", err)
	}
	if got.Version != 2 || !got.Padding || !got.Extension || !got.Marker {
		t.Fatalf("flags wrong: %+v", got)
	}
	if got.PayloadType != 96 || got.SequenceNumber != 0xFFFF {
		t.Fatalf("PT/seq = %d/%d", got.PayloadType, got.SequenceNumber)
	}
	if got.Timestamp != 0x12345678 || got.SSRC != 0xDEADBEEF {
		t.Fatalf("ts/ssrc = %x/%x", got.Timestamp, got.SSRC)
	}
	if len(got.CSRC) != 2 || got.CSRC[0] != 0x01020304 || got.CSRC[1] != 0x05060708 {
		t.Fatalf("CSRC = %x", got.CSRC)
	}
	if got.PaddingSize != 3 {
		t.Fatalf("PaddingSize = %d, want 3", got.PaddingSize)
	}
	if string(got.Payload) != "hello-rtp-payload" {
		t.Fatalf("payload = %q", got.Payload)
	}
	if got.RawProfile != OneByteExtensionProfile {
		t.Fatalf("profile = 0x%04x, want 0xbeDE", got.RawProfile)
	}
	if len(got.Extensions) != 2 {
		t.Fatalf("extensions = %d, want 2", len(got.Extensions))
	}
	if got.Extensions[0].ID != 1 || !bytes.Equal(got.Extensions[0].Data, []byte{0xAA}) {
		t.Fatalf("ext0 = %+v", got.Extensions[0])
	}
	if got.Extensions[1].ID != 14 || len(got.Extensions[1].Data) != 16 {
		t.Fatalf("ext1 = %+v", got.Extensions[1])
	}

	// Re-marshal the decoded packet and compare byte-for-byte (padding fill
	// bytes are normalized to zero except the count octet).
	wire2, err := got.Marshal()
	if err != nil {
		t.Fatalf("re-Marshal: %v", err)
	}
	if !bytes.Equal(wire, wire2) {
		t.Fatalf("round-trip wire mismatch\nfirst:  %x\nsecond: %x", wire, wire2)
	}
}

func TestRTPExtensionFormats(t *testing.T) {
	// Two-byte format with an ID that cannot fit one-byte (ID 200).
	p := &Packet{
		PayloadType:     100,
		SequenceNumber:  7,
		Timestamp:       42,
		SSRC:            9,
		Extensions:      []Extension{{ID: 200, Data: []byte{1, 2, 3}}},
		ExtensionFormat: ExtensionFormatTwoByte,
		Payload:         []byte("x"),
	}
	wire, err := p.Marshal()
	if err != nil {
		t.Fatal(err)
	}
	// Extension header starts at offset 12: profile 0x1000, length words 1
	// (element = 2 header + 3 data = 5, padded to 8 -> 2 words? wait padTo4(5)=8 -> words=2).
	if prof := uint16(wire[12])<<8 | uint16(wire[13]); prof != TwoByteExtensionProfile {
		t.Fatalf("profile = 0x%04x", prof)
	}
	words := int(uint16(wire[14])<<8 | uint16(wire[15]))
	if words != 2 {
		t.Fatalf("ext length words = %d, want 2", words)
	}
	got, err := UnmarshalPacket(wire)
	if err != nil {
		t.Fatal(err)
	}
	if len(got.Extensions) != 1 || got.Extensions[0].ID != 200 || !bytes.Equal(got.Extensions[0].Data, []byte{1, 2, 3}) {
		t.Fatalf("two-byte ext round trip failed: %+v", got.Extensions)
	}

	// Auto format must select two-byte for ID 200.
	pAuto := &Packet{PayloadType: 100, SequenceNumber: 7, Timestamp: 42, SSRC: 9,
		Extensions: []Extension{{ID: 200, Data: []byte{1}}}, Payload: []byte("x")}
	wireAuto, err := pAuto.Marshal()
	if err != nil {
		t.Fatal(err)
	}
	if prof := uint16(wireAuto[12])<<8 | uint16(wireAuto[13]); prof != TwoByteExtensionProfile {
		t.Fatalf("auto profile = 0x%04x, want 0x1000", prof)
	}

	// Auto selects one-byte for a fitting element, including 16-byte data.
	pOne := &Packet{PayloadType: 100, SequenceNumber: 7, Timestamp: 42, SSRC: 9,
		Extensions: []Extension{{ID: 3, Data: bytes.Repeat([]byte{0xAB}, 16)}}, Payload: []byte("x")}
	wireOne, err := pOne.Marshal()
	if err != nil {
		t.Fatal(err)
	}
	if prof := uint16(wireOne[12])<<8 | uint16(wireOne[13]); prof != OneByteExtensionProfile {
		t.Fatalf("auto profile = 0x%04x, want 0xbeDE", prof)
	}
}

func TestOneByteExtensionPaddingAndReserved(t *testing.T) {
	// Element id=1 len=1 (bytes 0x10 0xAA), then three zero padding octets.
	raw := []byte{0x10, 0xAA, 0x00, 0x00, 0x00}
	got, err := DecodeOneByteExtensions(raw)
	if err != nil {
		t.Fatal(err)
	}
	if len(got) != 1 || got[0].ID != 1 || got[0].Data[0] != 0xAA {
		t.Fatalf("decode with padding = %+v", got)
	}

	if _, err := DecodeOneByteExtensions([]byte{0xF0}); !errors.Is(err, ErrBadExtensionID) {
		t.Fatalf("reserved id 15: err = %v, want ErrBadExtensionID", err)
	}
	// Header 0x12 => id=1, length nibble=2 -> 3 data bytes, but only one
	// data byte is present.
	if _, err := DecodeOneByteExtensions([]byte{0x12, 0xAA}); !errors.Is(err, ErrExtensionShort) {
		t.Fatalf("truncated element: err = %v", err)
	}
	if _, err := DecodeOneByteExtensions([]byte{0x01}); !errors.Is(err, ErrBadExtensionID) {
		t.Fatalf("id 0 header: err = %v, want ErrBadExtensionID", err)
	}
	if _, err := DecodeTwoByteExtensions([]byte{0xFF, 0x00}); !errors.Is(err, ErrBadExtensionID) {
		t.Fatalf("reserved two-byte id 255: err = %v", err)
	}
	if _, err := EncodeOneByteExtensions([]Extension{{ID: 1, Data: make([]byte, 17)}}); err == nil {
		t.Fatal("one-byte data length 17 must fail")
	}
}

func TestRTPStrictDecodingErrors(t *testing.T) {
	if _, err := UnmarshalPacket(make([]byte, 11)); !errors.Is(err, ErrShortPacket) {
		t.Fatalf("short packet err = %v", err)
	}

	// Version 3.
	badVer := make([]byte, 12)
	badVer[0] = 0xC0
	if _, err := UnmarshalPacket(badVer); !errors.Is(err, ErrBadVersion) {
		t.Fatalf("bad version err = %v", err)
	}

	// CC=3 but no CSRC bytes.
	badCSRC := make([]byte, 12)
	badCSRC[0] = RTPVersion<<6 | 3
	if _, err := UnmarshalPacket(badCSRC); !errors.Is(err, ErrBadCSRC) {
		t.Fatalf("bad CSRC err = %v", err)
	}

	// X bit set, extension length claims 100 words but buffer is short.
	badExt := make([]byte, 16)
	badExt[0] = RTPVersion<<6 | 0x10
	badExt[1] = 96
	badExt[12], badExt[13] = 0xBE, 0xDE
	badExt[14], badExt[15] = 0x00, 0x64 // 100 words
	if _, err := UnmarshalPacket(badExt); !errors.Is(err, ErrBadExtension) {
		t.Fatalf("bad extension err = %v", err)
	}

	// Padding bit with count zero.
	badPad := make([]byte, 12)
	badPad[0] = RTPVersion<<6 | 0x20
	badPad[11] = 0
	if _, err := UnmarshalPacket(badPad); !errors.Is(err, ErrBadPadding) {
		t.Fatalf("zero padding err = %v", err)
	}

	// Padding count larger than the packet.
	badPad2 := make([]byte, 12)
	badPad2[0] = RTPVersion<<6 | 0x20
	badPad2[11] = 200
	if _, err := UnmarshalPacket(badPad2); !errors.Is(err, ErrBadPadding) {
		t.Fatalf("huge padding err = %v", err)
	}
}

func TestRTPMarshalValidation(t *testing.T) {
	p := &Packet{PayloadType: 200, SequenceNumber: 1, Timestamp: 1, SSRC: 1}
	if _, err := p.Marshal(); err == nil {
		t.Fatal("payload type >127 must fail")
	}
	p2 := &Packet{PayloadType: 96, CSRC: make([]uint32, 16)}
	if _, err := p2.Marshal(); err == nil {
		t.Fatal("CC >15 must fail")
	}
}

func TestRawOpaqueExtensionRoundTrip(t *testing.T) {
	p := &Packet{
		PayloadType:    96,
		SequenceNumber: 5,
		Timestamp:      9,
		SSRC:           7,
		RawProfile:     0x1234,
		RawExtension:   []byte{1, 2, 3, 4, 5, 6, 7, 8},
		Payload:        []byte("data"),
	}
	wire, err := p.Marshal()
	if err != nil {
		t.Fatal(err)
	}
	got, err := UnmarshalPacket(wire)
	if err != nil {
		t.Fatal(err)
	}
	if got.RawProfile != 0x1234 || !bytes.Equal(got.RawExtension, []byte{1, 2, 3, 4, 5, 6, 7, 8}) {
		t.Fatalf("opaque extension lost: profile=%x raw=%x", got.RawProfile, got.RawExtension)
	}
}
