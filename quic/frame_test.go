package quic

import "testing"

func TestAckFrameRoundTripMultiRange(t *testing.T) {
	f := &AckFrame{
		LargestAcked:     1000,
		AckDelayMicrosec: 87 << 3, // 87 units at exponent 3
		Ranges: []AckRange{
			{Smallest: 995, Largest: 1000},
			{Smallest: 900, Largest: 990}, // gap 991..994 (4 packets => gap 3)
			{Smallest: 10, Largest: 20},
		},
		ECN: ECNCounts{ECT0: 7, ECT1: 0, ECNCE: 3, Present: true},
	}
	b, err := EncodeAckFrame(f, 3)
	if err != nil {
		t.Fatalf("encode: %v", err)
	}
	got, err := DecodeAckFrame(b, 3)
	if err != nil {
		t.Fatalf("decode: %v", err)
	}
	if got.LargestAcked != f.LargestAcked || got.AckDelayMicrosec != f.AckDelayMicrosec {
		t.Fatalf("header mismatch: %+v", got)
	}
	if len(got.Ranges) != len(f.Ranges) {
		t.Fatalf("range count: got %d want %d", len(got.Ranges), len(f.Ranges))
	}
	for i := range f.Ranges {
		if got.Ranges[i] != f.Ranges[i] {
			t.Fatalf("range %d: got %+v want %+v", i, got.Ranges[i], f.Ranges[i])
		}
	}
	if !got.ECN.Present || got.ECN.ECNCE != 3 || got.ECN.ECT0 != 7 {
		t.Fatalf("ecn mismatch: %+v", got.ECN)
	}
	for _, pn := range []uint64{996, 1000, 900, 990, 10, 20} {
		if !got.Contains(pn) {
			t.Fatalf("frame should contain %d", pn)
		}
	}
	for _, pn := range []uint64{991, 994, 899, 21, 9} {
		if got.Contains(pn) {
			t.Fatalf("frame must not contain %d", pn)
		}
	}
}

func TestDecodeAckFrameRejectsBadRanges(t *testing.T) {
	// Hand-crafted frame: type 0x02, largest=5, delay=0, range count=1,
	// first range=0, then an impossible gap of 100.
	raw := []byte{0x02, 0x05, 0x00, 0x01, 0x00, 0x40, 0x64, 0x00}
	if _, err := DecodeAckFrame(raw, 3); err == nil {
		t.Fatal("expected malformed-range error")
	}
}

func TestVarIntBoundaries(t *testing.T) {
	for _, v := range []uint64{0, 63, 64, 16383, 16384, 1 << 29, 1 << 30, maxVarInt} {
		w := &byteWriter{}
		w.putVarInt(v)
		r := &byteReader{buf: w.buf}
		got, err := r.varInt()
		if err != nil || got != v {
			t.Fatalf("varint %d round trip: got %d err %v", v, got, err)
		}
	}
}
