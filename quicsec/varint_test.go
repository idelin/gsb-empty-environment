package quicsec

import (
	"errors"
	"testing"
)

func TestDecodeVarIntRFCVectors(t *testing.T) {
	cases := []struct {
		raw   []byte
		value uint64
		n     int
	}{
		{[]byte{0xc2, 0x19, 0x7c, 0x5e, 0xff, 0x14, 0xe8, 0x8c}, 151288809941952652, 8},
		{[]byte{0x9d, 0x7f, 0x3e, 0x7d}, 494878333, 4},
		{[]byte{0x7b, 0xbd}, 15293, 2},
		{[]byte{0x25}, 37, 1},
	}
	for _, tc := range cases {
		v, n, err := DecodeVarInt(tc.raw)
		if err != nil {
			t.Fatalf("DecodeVarInt(%x): unexpected error %v", tc.raw, err)
		}
		if v != tc.value || n != tc.n {
			t.Fatalf("DecodeVarInt(%x) = (%d,%d), want (%d,%d)", tc.raw, v, n, tc.value, tc.n)
		}
	}
}

func TestDecodeVarIntBoundaries(t *testing.T) {
	cases := []struct {
		value uint64
		n     int
	}{
		{0, 1}, {63, 1}, {64, 2}, {16383, 2},
		{16384, 4}, {1073741823, 4}, {1073741824, 8}, {MaxVarInt, 8},
	}
	for _, tc := range cases {
		enc, err := EncodeVarInt(tc.value)
		if err != nil {
			t.Fatalf("EncodeVarInt(%d): %v", tc.value, err)
		}
		if len(enc) != tc.n {
			t.Fatalf("encoding length for %d = %d, want %d", tc.value, len(enc), tc.n)
		}
		got, n, err := DecodeVarInt(enc)
		if err != nil || got != tc.value || n != tc.n {
			t.Fatalf("roundtrip %d: got (%d,%d,%v)", tc.value, got, n, err)
		}
	}
}

func TestDecodeVarIntTruncated(t *testing.T) {
	for _, raw := range [][]byte{
		nil,
		{},
		{0x7b},             // 2-byte form, only 1 byte
		{0x9d, 0x7f},       // 4-byte form, only 2
		{0xc2, 0x19, 0x7c}, // 8-byte form, only 3
	} {
		if _, _, err := DecodeVarInt(raw); !errors.Is(err, ErrTruncated) {
			t.Fatalf("DecodeVarInt(%x) err = %v, want ErrTruncated", raw, err)
		}
	}
}

func TestEncodeVarIntOverflow(t *testing.T) {
	if _, err := EncodeVarInt(MaxVarInt + 1); !errors.Is(err, ErrVarIntOverflow) {
		t.Fatalf("overflow encode err = %v", err)
	}
	if _, err := VarIntLen(MaxVarInt + 1); !errors.Is(err, ErrVarIntOverflow) {
		t.Fatalf("overflow VarIntLen err = %v", err)
	}
}
