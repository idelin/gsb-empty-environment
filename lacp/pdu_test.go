package lacp

import (
	"bytes"
	"testing"
)

func testPDU() *LACPDU {
	return &LACPDU{
		Actor: InfoTLV{
			SystemPriority: 0x1122,
			System:         [6]byte{0x00, 0x11, 0x22, 0x33, 0x44, 0x55},
			Key:            0x3344,
			PortPriority:   0x5566,
			PortNumber:     0x7788,
			State:          StateActivity | StateAggregation | StateSync | StateDistributing,
		},
		Partner: InfoTLV{
			SystemPriority: 0x99aa,
			System:         [6]byte{0x66, 0x77, 0x88, 0x99, 0xaa, 0xbb},
			Key:            0xbbcc,
			PortPriority:   0x0102,
			PortNumber:     0x0304,
			State:          StateTimeout | StateCollecting | StateExpired,
		},
		CollectorMaxDelay: 0x0a0b,
	}
}

func TestStateBitAssignments(t *testing.T) {
	cases := []struct {
		flag State
		want byte
	}{
		{StateActivity, 0x01},
		{StateTimeout, 0x02},
		{StateAggregation, 0x04},
		{StateSync, 0x08},
		{StateCollecting, 0x10},
		{StateDistributing, 0x20},
		{StateDefaulted, 0x40},
		{StateExpired, 0x80},
	}
	for _, c := range cases {
		if byte(c.flag) != c.want {
			t.Fatalf("flag %d = 0x%02x, want 0x%02x", c.flag, byte(c.flag), c.want)
		}
	}
}

func TestMarshalFixed110Octets(t *testing.T) {
	frame, err := testPDU().MarshalBinary()
	if err != nil {
		t.Fatal(err)
	}
	if len(frame) != LACPDUSize {
		t.Fatalf("length = %d, want %d", len(frame), LACPDUSize)
	}
	if frame[0] != 0x01 {
		t.Fatalf("subtype = 0x%02x, want 0x01", frame[0])
	}
	if frame[1] != 0x01 {
		t.Fatalf("version = 0x%02x, want 0x01", frame[1])
	}
	if frame[2] != TLVActorInfo || frame[22] != TLVPartnerInfo || frame[42] != TLVCollectorInfo {
		t.Fatalf("TLV type bytes wrong: %x", []byte{frame[2], frame[22], frame[42]})
	}
	if v := be16(frame[3:5]); v != 20 {
		t.Fatalf("actor TLV length = %d, want 20", v)
	}
	if v := be16(frame[23:25]); v != 20 {
		t.Fatalf("partner TLV length = %d, want 20", v)
	}
	if v := be16(frame[43:45]); v != 16 {
		t.Fatalf("collector TLV length = %d, want 16", v)
	}
	if v := be16(frame[45:47]); v != 0x0a0b {
		t.Fatalf("collector max delay = 0x%04x", v)
	}
	if frame[20] != 0 || frame[21] != 0 {
		t.Fatal("actor reserved octets must be zero")
	}
	for i := offTerminatorTLV; i < LACPDUSize; i++ {
		if frame[i] != 0 {
			t.Fatalf("terminator/padding octet %d = 0x%02x, want zero", i, frame[i])
		}
	}
	wantActorState := byte(StateActivity | StateAggregation | StateSync | StateDistributing)
	if frame[offActorTLV+17] != wantActorState {
		t.Fatalf("actor state = 0x%02x, want 0x%02x", frame[offActorTLV+17], wantActorState)
	}
	wantPartnerState := byte(StateTimeout | StateCollecting | StateExpired)
	if frame[offPartnerTLV+17] != wantPartnerState {
		t.Fatalf("partner state = 0x%02x, want 0x%02x", frame[offPartnerTLV+17], wantPartnerState)
	}
}

func TestCodecRoundTrip(t *testing.T) {
	orig := testPDU()
	frame, err := orig.MarshalBinary()
	if err != nil {
		t.Fatal(err)
	}
	got, err := ParseLACPDU(frame)
	if err != nil {
		t.Fatal(err)
	}
	re, err := got.MarshalBinary()
	if err != nil {
		t.Fatal(err)
	}
	if !bytes.Equal(frame, re) {
		t.Fatal("re-marshal differs from original")
	}
	if got.Actor != orig.Actor || got.Partner != orig.Partner ||
		got.CollectorMaxDelay != orig.CollectorMaxDelay {
		t.Fatalf("round trip mismatch:\n got=%+v\nwant=%+v", got, orig)
	}
}

func TestUnmarshalRejectsMalformed(t *testing.T) {
	good, _ := testPDU().MarshalBinary()

	cases := []struct {
		name string
		mut  func([]byte) []byte
	}{
		{"short length", func(b []byte) []byte { return b[:109] }},
		{"long length", func(b []byte) []byte { return append(b, 0) }},
		{"bad subtype", func(b []byte) []byte { b[0] = 0x02; return b }},
		{"bad version", func(b []byte) []byte { b[1] = 0x02; return b }},
		{"bad actor type", func(b []byte) []byte { b[2] = 0x09; return b }},
		{"bad partner length", func(b []byte) []byte { b[23] = 0x00; b[24] = 0x10; return b }},
		{"bad collector type", func(b []byte) []byte { b[42] = 0x09; return b }},
		{"nonzero reserved", func(b []byte) []byte { b[20] = 0xff; return b }},
		{"nonzero terminator", func(b []byte) []byte { b[58] = 0x01; return b }},
		{"nonzero padding", func(b []byte) []byte { b[109] = 0x01; return b }},
	}
	for _, c := range cases {
		t.Run(c.name, func(t *testing.T) {
			b := bytes.Clone(good)
			b = c.mut(b)
			var p LACPDU
			if err := p.UnmarshalBinary(b); err == nil {
				t.Fatalf("%s: expected error, got nil", c.name)
			}
		})
	}
}

func be16(b []byte) uint16 { return uint16(b[0])<<8 | uint16(b[1]) }
