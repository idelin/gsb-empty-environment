package chm

import (
	"math"
	"testing"
)

func TestEncintRoundTrip(t *testing.T) {
	values := []uint64{
		0, 1, 2, 63, 64, 127, 128, 129, 255, 256, 16383, 16384,
		0xffff, 0x10000, 0x7fffffffffffffff, math.MaxUint64,
	}
	for _, v := range values {
		encoded := encodeEncint(v)
		got, next, err := decodeEncint(encoded, 0, len(encoded))
		if err != nil {
			t.Fatalf("decode(%d) encoded=% x: unexpected error %v", v, encoded, err)
		}
		if got != v {
			t.Fatalf("round trip %d -> % x -> %d", v, encoded, got)
		}
		if next != len(encoded) {
			t.Fatalf("next=%d len=%d for value %d", next, len(encoded), v)
		}
	}
}

func TestEncintRejectsLeading0x80(t *testing.T) {
	cases := [][]byte{
		{0x80, 0x00},       // canonical value 0 with leading zero group
		{0x80, 0x81, 0x00}, // leading 0x80 anywhere at start
		{0x80},             // bare leading 0x80 with continuation and no end
	}
	for i, c := range cases {
		if _, _, err := decodeEncint(c, 0, len(c)); err != errEncintNonCanonical && err != errEncintTruncated {
			t.Fatalf("case %d bytes=% x: expected non-canonical/truncated, got %v", i, c, err)
		}
	}
	// The specific mandated rejection: first byte exactly 0x80.
	if _, _, err := decodeEncint([]byte{0x80, 0x00}, 0, 2); err != errEncintNonCanonical {
		t.Fatalf("expected errEncintNonCanonical, got %v", err)
	}
}

func TestEncintRejectsTruncation(t *testing.T) {
	// 0x81 promises continuation but the window ends before a terminal byte.
	if _, _, err := decodeEncint([]byte{0x81}, 0, 1); err != errEncintTruncated {
		t.Fatalf("expected truncation error, got %v", err)
	}
	// Empty window.
	if _, _, err := decodeEncint(nil, 0, 0); err != errEncintTruncated {
		t.Fatalf("expected truncation on empty window, got %v", err)
	}
}

func TestEncintRejectsOverflow(t *testing.T) {
	// Ten continuation-bearing 0x7f groups followed by a terminal group:
	// 71 data bits -> overflow.
	bad := make([]byte, 12)
	for i := 0; i < 11; i++ {
		bad[i] = 0xff // continuation + 7 data bits of ones
	}
	bad[11] = 0x01 // terminal
	if _, _, err := decodeEncint(bad, 0, len(bad)); err != errEncintOverflow {
		t.Fatalf("expected overflow error, got %v", err)
	}

	// A 10-byte encoding whose leading group carries more than one bit also
	// exceeds uint64.
	bad2 := []byte{0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0x01}
	if _, _, err := decodeEncint(bad2, 0, len(bad2)); err != errEncintOverflow {
		t.Fatalf("expected overflow for >64-bit prefix, got %v", err)
	}
}

func TestEncintWindowedDecode(t *testing.T) {
	// Decode inside a larger buffer using an explicit end boundary.
	buf := []byte{0x00, 0x81, 0x00, 0xff, 0xff}
	v, next, err := decodeEncint(buf, 1, 3)
	if err != nil || v != 128 || next != 3 {
		t.Fatalf("windowed decode got v=%d next=%d err=%v", v, next, err)
	}
}
