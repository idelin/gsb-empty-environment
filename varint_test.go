package woff2guard

import (
	"errors"
	"testing"
)

func TestDecodeUIntBase128(t *testing.T) {
	tests := []struct {
		name string
		data []byte
		want uint32
		size int
	}{
		{name: "zero", data: []byte{0x00}, want: 0, size: 1},
		{name: "single byte max", data: []byte{0x7f}, want: 127, size: 1},
		{name: "two bytes", data: []byte{0x81, 0x00}, want: 128, size: 2},
		{name: "uint32 max", data: []byte{0x8f, 0xff, 0xff, 0xff, 0x7f}, want: 0xffffffff, size: 5},
	}
	for _, test := range tests {
		t.Run(test.name, func(t *testing.T) {
			got, size, err := DecodeUIntBase128(test.data)
			if err != nil {
				t.Fatalf("DecodeUIntBase128() error = %v", err)
			}
			if got != test.want || size != test.size {
				t.Fatalf("DecodeUIntBase128() = (%d, %d), want (%d, %d)", got, size, test.want, test.size)
			}
		})
	}
}

func TestDecodeUIntBase128LeadingZero(t *testing.T) {
	_, _, err := DecodeUIntBase128([]byte{0x80, 0x01})
	assertDefectCode(t, err, DefectUIntBase128LeadingZero)
}

func TestDecodeUIntBase128Overflow(t *testing.T) {
	_, _, err := DecodeUIntBase128([]byte{0x90, 0x80, 0x80, 0x80, 0x00})
	assertDefectCode(t, err, DefectUIntBase128Overflow)
}

func TestDecodeUIntBase128TooLong(t *testing.T) {
	_, _, err := DecodeUIntBase128([]byte{0x81, 0x80, 0x80, 0x80, 0x80, 0x00})
	assertDefectCode(t, err, DefectUIntBase128TooLong)
}

func TestDecodeUIntBase128Truncated(t *testing.T) {
	_, _, err := DecodeUIntBase128([]byte{0x81})
	assertDefectCode(t, err, DefectUIntBase128Truncated)
}

func TestDecode255UInt16(t *testing.T) {
	tests := []struct {
		name string
		data []byte
		want uint16
		size int
	}{
		{name: "direct", data: []byte{252}, want: 252, size: 1},
		{name: "254 lower", data: []byte{254, 0}, want: 253, size: 2},
		{name: "254 upper", data: []byte{254, 255}, want: 508, size: 2},
		{name: "255 lower", data: []byte{255, 0}, want: 509, size: 2},
		{name: "255 upper", data: []byte{255, 255}, want: 764, size: 2},
		{name: "253 lower", data: []byte{253, 0x02, 0xfd}, want: 765, size: 3},
		{name: "253 max", data: []byte{253, 0xff, 0xff}, want: 65535, size: 3},
	}
	for _, test := range tests {
		t.Run(test.name, func(t *testing.T) {
			got, size, err := Decode255UInt16(test.data)
			if err != nil {
				t.Fatalf("Decode255UInt16() error = %v", err)
			}
			if got != test.want || size != test.size {
				t.Fatalf("Decode255UInt16() = (%d, %d), want (%d, %d)", got, size, test.want, test.size)
			}
		})
	}
}

func TestDecode255UInt16NonCanonical(t *testing.T) {
	_, _, err := Decode255UInt16([]byte{253, 0x00, 0x64})
	assertDefectCode(t, err, Defect255UInt16NonCanonical)
}

func TestDecode255UInt16Truncated(t *testing.T) {
	tests := [][]byte{{}, {253}, {253, 0x02}, {254}, {255}}
	for _, data := range tests {
		_, _, err := Decode255UInt16(data)
		assertDefectCode(t, err, Defect255UInt16Truncated)
	}
}

func assertDefectCode(t *testing.T, err error, want DefectCode) {
	t.Helper()
	if err == nil {
		t.Fatalf("expected error with code %s, got nil", want)
	}
	var decodeErr *DecodeError
	if !errors.As(err, &decodeErr) {
		t.Fatalf("error %v is not a *DecodeError", err)
	}
	if decodeErr.Code != want {
		t.Fatalf("error code = %s, want %s", decodeErr.Code, want)
	}
}
