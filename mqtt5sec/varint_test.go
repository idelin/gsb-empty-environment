package mqtt5sec

import (
	"errors"
	"testing"
)

func TestDecodeVarIntCanonical(t *testing.T) {
	cases := []struct {
		wire []byte
		want uint32
		n    int
	}{
		{[]byte{0x00}, 0, 1},
		{[]byte{0x7f}, 127, 1},
		{[]byte{0x80, 0x01}, 128, 2},
		{[]byte{0xff, 0x7f}, 16383, 2},
		{[]byte{0x80, 0x80, 0x01}, 16384, 3},
		{[]byte{0xff, 0xff, 0xff, 0x7f}, MaxVarIntValue, 4},
	}
	for _, tc := range cases {
		got, n, err := DecodeVarInt(tc.wire)
		if err != nil {
			t.Fatalf("DecodeVarInt(% x): unexpected error %v", tc.wire, err)
		}
		if got != tc.want || n != tc.n {
			t.Fatalf("DecodeVarInt(% x) = (%d,%d), want (%d,%d)",
				tc.wire, got, n, tc.want, tc.n)
		}
		enc, err := EncodeVarInt(tc.want)
		if err != nil {
			t.Fatalf("EncodeVarInt(%d): %v", tc.want, err)
		}
		if len(enc) != len(tc.wire) {
			t.Fatalf("EncodeVarInt(%d) = % x, want minimal % x",
				tc.want, enc, tc.wire)
		}
	}
}

func TestDecodeVarIntMalformed(t *testing.T) {
	cases := []struct {
		name string
		wire []byte
		want error
	}{
		// Continuation bit set on byte four => fifth byte required.
		{"five-byte-continuation", []byte{0xff, 0xff, 0xff, 0xff, 0x00}, ErrVarIntTooLong},
		// Non-canonical: trailing zero continuation byte (0x80 0x00 == 0).
		{"non-canonical-zero-tail", []byte{0x80, 0x00}, ErrVarIntNonCanonical},
		{"non-canonical-80-80-00", []byte{0x80, 0x80, 0x00}, ErrVarIntNonCanonical},
		{"non-canonical-ff-80-00", []byte{0xff, 0x80, 0x00}, ErrVarIntNonCanonical},
		// Truncated: continuation requested but input ends.
		{"truncated-one", []byte{0x80}, ErrVarIntTruncated},
		{"truncated-three", []byte{0x80, 0x80, 0x80}, ErrVarIntTruncated},
		{"empty", []byte{}, ErrVarIntTruncated},
	}
	for _, tc := range cases {
		t.Run(tc.name, func(t *testing.T) {
			_, _, err := DecodeVarInt(tc.wire)
			if !errors.Is(err, tc.want) {
				t.Fatalf("DecodeVarInt(% x) err = %v, want %v", tc.wire, err, tc.want)
			}
		})
	}
}

func TestEncodeVarIntOverflow(t *testing.T) {
	if _, err := EncodeVarInt(MaxVarIntValue + 1); !errors.Is(err, ErrVarIntTooLong) {
		t.Fatalf("overflow err = %v, want ErrVarIntTooLong", err)
	}
}

// TestPacketRejectsMalformedVarInt ensures the packet decoder surfaces a
// malformed remaining-length VBI instead of reading out of bounds.
func TestPacketRejectsMalformedVarInt(t *testing.T) {
	// CONNECT type with non-canonical remaining length.
	wire := []byte{0x10, 0x80, 0x00}
	if _, _, err := Decode(wire); !errors.Is(err, ErrVarIntNonCanonical) {
		t.Fatalf("Decode non-canonical VBI err = %v, want ErrVarIntNonCanonical", err)
	}
	// Five-byte remaining length.
	wire = []byte{0x10, 0xff, 0xff, 0xff, 0xff, 0x00}
	if _, _, err := Decode(wire); !errors.Is(err, ErrVarIntTooLong) {
		t.Fatalf("Decode overlong VBI err = %v, want ErrVarIntTooLong", err)
	}
	// Truncated remaining length.
	wire = []byte{0x10, 0x80}
	if _, _, err := Decode(wire); !errors.Is(err, ErrVarIntTruncated) {
		t.Fatalf("Decode truncated VBI err = %v, want ErrVarIntTruncated", err)
	}
}
